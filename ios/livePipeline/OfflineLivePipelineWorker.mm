#include "OfflineLivePipelineWorker.h"
#include "TxtMetaBridge.h"
#include "ort/ProviderError.h"

#include <algorithm>
#include <chrono>
#include <new>
#include <stdexcept>

OfflineLivePipelineWorker::OfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<PaLiveEntry> audioInput,
  std::string audioSegmentInputBufferId,
  std::shared_ptr<TxtLiveEntry> textInput
)
  : attachedSegmentationEngineId_(std::move(attachedSegmentationEngineId)),
    audioInput_(std::move(audioInput)),
    audioSegmentInputBufferId_(std::move(audioSegmentInputBufferId)),
    textInput_(std::move(textInput))
{
  this->pipelineId = std::move(pipelineId);
}

OfflineLivePipelineWorker::~OfflineLivePipelineWorker() {
  release();
}

void OfflineLivePipelineWorker::start() {
  bool expected = false;
  if (!running.compare_exchange_strong(expected, true)) {
    return;
  }

  stopRequested_.store(false);

  try {
    // With a text input the segments come from the text buffer's commits: its segment buffer is
    // only watched (gone fails the pipeline), never read, the same as on Android.
    if (!audioSegmentInputBufferId_.empty() && !textInput_) {
      std::string err;
      audioCursorId_ = seg_live_create_cursor(audioSegmentInputBufferId_, &err);
      if (audioCursorId_ < 0) {
        throw std::runtime_error(err.empty() ? "Failed to create audio segment cursor" : err);
      }
    }

    if (textInput_) {
      textCursorId_ = textInput_->createSegmentCursor();
    }

    attachCommitListener();
    startWorkerThread();
  } catch (...) {
    // A start that failed leaves nothing running: not running, no listener, no cursor. A failing
    // undo step never replaces the original failure.
    running.store(false);
    try {
      detachCommitListener();
    } catch (...) {
    }
    try {
      releaseCursors();
    } catch (...) {
    }
    throw;
  }
}

void OfflineLivePipelineWorker::startWorkerThread() {
  workerThread_ = std::thread([this]() {
    try {
      runLoop();
    } catch (const SoInputGoneError &e) {
      failInputGone(e);
    } catch (const std::exception &e) {
      recordFailure(&e);
    } catch (...) {
      recordFailure(nullptr);
    }
    // The run is over: free what the inputs hold now (a released input's storage), before the
    // pipeline reports that it stopped.
    releaseInputs();
    // Complete commands queued after runLoop drained but before running=false.
    {
      std::lock_guard<std::mutex> cmdLock(cmdMtx_);
      while (!commandQueue_.empty()) {
        PipelineCommand cmd = std::move(commandQueue_.front());
        commandQueue_.pop_front();
        try {
          cmd.completion.set_value();
        } catch (...) {
        }
      }
      running.store(false);
    }
  });
}

void OfflineLivePipelineWorker::stop() {
  if (stopRequested_.exchange(true)) {
    return;
  }
  waitCv_.notify_all();
}

std::future<void> OfflineLivePipelineWorker::flush() {
  PipelineCommand cmd;
  cmd.type = PipelineCommand::Flush;
  auto future = cmd.completion.get_future();
  {
    std::lock_guard<std::mutex> cmdLock(cmdMtx_);
    if (!running.load()) {
      try {
        cmd.completion.set_value();
      } catch (...) {
      }
      return future;
    }
    commandQueue_.push_back(std::move(cmd));
  }
  waitCv_.notify_all();
  return future;
}

std::future<void> OfflineLivePipelineWorker::reset() {
  PipelineCommand cmd;
  cmd.type = PipelineCommand::Reset;
  auto future = cmd.completion.get_future();
  {
    std::lock_guard<std::mutex> cmdLock(cmdMtx_);
    if (!running.load()) {
      try {
        cmd.completion.set_value();
      } catch (...) {
      }
      return future;
    }
    commandQueue_.push_back(std::move(cmd));
  }
  waitCv_.notify_all();
  return future;
}

void OfflineLivePipelineWorker::addUnitsWritten(int64_t units) {
  if (units <= 0) return;
  std::lock_guard<std::mutex> statusLock(statusMtx_);
  unitsWritten_ += units;
}

StreamingPipelineStatus OfflineLivePipelineWorker::getStatus() {
  std::lock_guard<std::mutex> statusLock(statusMtx_);
  return StreamingPipelineStatus{
    running.load(),
    chunksProcessed_,
    unitsRead_,
    unitsWritten_,
    error_,
    errorCode_,
    outputFinalized_.load(),
    errorBuffer_,
  };
}

void OfflineLivePipelineWorker::release() {
  // StopActive and the completion watcher can both release the same worker: run the teardown
  // once; a second concurrent caller waits here until the first finished.
  std::call_once(releaseOnce_, [this]() {
    stop();
    waitCv_.notify_all();

    if (workerThread_.joinable() && workerThread_.get_id() != std::this_thread::get_id()) {
      workerThread_.join();
    }

    detachCommitListener();
    releaseCursors();
    detachSegmentationEngineSafe(false);
    onRelease();
  });
}

void OfflineLivePipelineWorker::runLoop() {
  while (!stopRequested_.load()) {
    processCommands();

    DrainedSegment drained;
    bool hasSegment = drainNextSegment(&drained);
    // Nothing to read: an input that went away fails the pipeline instead of being waited for.
    if (!hasSegment) throwIfInputGone();
    if (!hasSegment && isInputFinalized()) {
      flushSegmentationEngineIfActive();
      hasSegment = drainNextSegment(&drained);
      if (!hasSegment) {
        break;
      }
    } else if (!hasSegment) {
      std::unique_lock<std::mutex> lock(waitMtx_);
      waitCv_.wait_for(lock, std::chrono::milliseconds(100));
      continue;
    }

    processSegment(drained);
    if (failedFatally_.load() || outputFinalized_.load()) break;
  }

  drainTail();
  drainRemainingCommands();
}

void OfflineLivePipelineWorker::processSegment(const DrainedSegment &drained) {
  try {
    onSegmentCommitted(drained.segment);
    std::lock_guard<std::mutex> statusLock(statusMtx_);
    chunksProcessed_ += 1;
    unitsRead_ += drained.unitsRead;
    return;
  } catch (const std::exception &e) {
    // A refused write: a released output fails the pipeline, a finalized one ends it normally;
    // any other exception (out of memory, an engine failure) keeps its own reason.
    SoError gone;
    const SoOutputRefusal refusal = so_output_refusal(e, outputs_, &gone);
    if (refusal == SoOutputRefusal::Gone) {
      failOutputGone(gone);
    } else if (refusal == SoOutputRefusal::Finalized ||
               (so_is_output_write_error(e) && outputFinalized_.load())) {
      endOnOutputFinalized();
    } else {
      recordFailure(&e);
    }
  } catch (...) {
    recordFailure(nullptr);
  }
}

void OfflineLivePipelineWorker::endOnOutputFinalized() {
  outputFinalized_.store(true);
  stop();
}

void OfflineLivePipelineWorker::endOnRefusedOutput() {
  bool finalized = false;
  SoError gone = outputs_.look(&finalized);
  if (gone) {
    failOutputGone(gone);
    return;
  }
  // Finalized (or a refusal that found the output still recording: as before, a normal end).
  endOnOutputFinalized();
}

void OfflineLivePipelineWorker::failOutputGone(const SoError &gone) {
  {
    std::lock_guard<std::mutex> statusLock(statusMtx_);
    so_set_output_gone_failure(gone, &error_, &errorCode_, &errorBuffer_);
  }
  failedFatally_.store(true);
  stop();
}

void OfflineLivePipelineWorker::recordFailure(const std::exception *e) {
  // A coded failure (an input or reference buffer that is gone, an engine that is not ready, a
  // module out-of-memory code) keeps its code, as in the streaming workers and on Android; one
  // that names a buffer, out of memory and a fatal module code stop the pipeline.
  if (const auto *coded = dynamic_cast<const SoCodedError *>(e)) {
    const std::string oom = outOfMemoryCode();
    const auto fatalCodes = fatalFailureCodes();
    const bool fatal =
        coded->bufferRole() != nullptr || (!oom.empty() && coded->code() == oom) ||
        std::find(fatalCodes.begin(), fatalCodes.end(), coded->code()) != fatalCodes.end();
    {
      std::lock_guard<std::mutex> statusLock(statusMtx_);
      errorCode_ = coded->code();
      error_ = coded->what();
      errorBuffer_ = so_error_buffer_of(*coded);
    }
    if (fatal) {
      failedFatally_.store(true);
      stop();
    }
    return;
  }
  const std::string oomCode = outOfMemoryCode();
  const std::string what = e != nullptr ? e->what() : "";
  // sherpa_onnx::ClassifyPipelineFailure (ort/ProviderError.h): out of memory by type or
  // process allocation text, or a run that failed off cpu (`<MODULE>_PROVIDER_FAILED: ...`).
  const sherpa_onnx::PipelineFailureKind kind = sherpa_onnx::ClassifyPipelineFailure(
      e, oomCode, moduleCodePrefix(), fatalFailureCodes());
  const bool outOfMemory = kind.out_of_memory;
  const bool providerFailed = kind.provider_failed;
  {
    std::lock_guard<std::mutex> statusLock(statusMtx_);
    errorCode_ = outOfMemory ? oomCode
               : providerFailed ? what.substr(0, what.find(':'))
               : !kind.module_code.empty() ? kind.module_code
                                           : failureCode();
    if (!what.empty()) {
      error_ = what;
    } else {
      error_ = outOfMemory ? "Not enough memory" : "OfflineLivePipelineWorker failed";
    }
  }
  // Out of memory, a provider failure and a fatal module code (fatalFailureCodes(), for
  // example TTS_LEXICON_MISSING) stop the pipeline: later segments would fail the
  // same way, and the app learns of it at once (the completion carries the code).
  if (kind.fatal()) {
    failedFatally_.store(true);
    stop();
  }
}

void OfflineLivePipelineWorker::processCommands() {
  while (true) {
    PipelineCommand cmd;
    {
      std::lock_guard<std::mutex> cmdLock(cmdMtx_);
      if (commandQueue_.empty()) {
        return;
      }
      cmd = std::move(commandQueue_.front());
      commandQueue_.pop_front();
    }

    if (cmd.type == PipelineCommand::Flush) {
      try {
        detachSegmentationEngineSafe(true);
        drainTail();
        cmd.completion.set_value();
      } catch (...) {
        cmd.completion.set_exception(std::current_exception());
      }
    } else {
      // Per sub-02 OQ-2.4, reset is intentionally a no-op in the shared base.
      cmd.completion.set_value();
    }
  }
}

void OfflineLivePipelineWorker::drainTail() {
  while (!failedFatally_.load() && !outputFinalized_.load()) {
    DrainedSegment drained;
    if (!drainNextSegment(&drained)) {
      return;
    }
    processSegment(drained);
  }
}

bool OfflineLivePipelineWorker::isInputFinalized() const {
  if (!audioInput_.get() && !textInput_.get()) {
    return true;
  }
  if (audioInput_) {
    return audioInput_->state == PaLiveEntry::FINISHED;
  }
  if (textInput_) {
    return textInput_->state == TxtLiveEntry::FINISHED;
  }
  return true;
}

void OfflineLivePipelineWorker::throwIfInputGone() const {
  // The held audio entry keeps a finished recording readable after its id goes.
  if (audioInput_ && pa_live_entry_input_state(audioInput_, audioInput_->bufferId) < 0) {
    throw so_input_gone_error(SoInputKind::Audio, audioInput_->bufferId);
  }
  if (textInput_ && txt_live_entry_input_state(textInput_, textInput_->bufferId) < 0) {
    throw so_input_gone_error(SoInputKind::Text, textInput_->bufferId);
  }
  if (!audioSegmentInputBufferId_.empty() && seg_live_input_state(audioSegmentInputBufferId_) < 0) {
    throw so_input_gone_error(SoInputKind::Segment, audioSegmentInputBufferId_);
  }
}

void OfflineLivePipelineWorker::failInputGone(const SoInputGoneError &e) {
  {
    std::lock_guard<std::mutex> statusLock(statusMtx_);
    errorCode_ = e.code();
    error_ = e.what();
  }
  failedFatally_.store(true);
  stop();
}

bool OfflineLivePipelineWorker::drainNextSegment(DrainedSegment *out) {
  if (!out) return false;

  if (!audioSegmentInputBufferId_.empty() && audioCursorId_ >= 0) {
    std::string err;
    int startIndex = -1;
    auto records = seg_live_drain_segments(
      audioSegmentInputBufferId_,
      audioCursorId_,
      1,
      &startIndex,
      &err
    );
    if (!err.empty()) {
      // A released segment buffer is a gone input, whatever the drain said.
      if (seg_live_input_state(audioSegmentInputBufferId_) < 0) {
        throw so_input_gone_error(SoInputKind::Segment, audioSegmentInputBufferId_);
      }
      throw std::runtime_error(err);
    }
    if (!records.empty()) {
      const auto &record = records.front();
      out->segment = CommittedSegmentSpeech{
        record.sourceAudioBufferId,
        record.startSample,
        record.endSample,
        record.sampleRate,
        record.durationUs,
        record.id,
        startIndex,
        record.payloadJson,
        record.hasConfidence,
        record.confidence,
      };
      out->unitsRead = std::max(0, record.endSample - record.startSample);
      return true;
    }
  }

  if (textInput_ && textCursorId_ >= 0) {
    auto segments = textInput_->drainSegments(textCursorId_, 1);
    if (!segments.empty()) {
      const auto &segment = segments.front();
      out->segment = CommittedSegmentText{
        segment.text,
        std::string("txtseg_") + textInput_->bufferId + "_" + std::to_string(segment.segmentIndex),
        segment.segmentIndex,
        0,
        static_cast<int>(segment.text.size()),
        segment.source,
        txtMetaDictFromJson(segment.metaJson),
      };
      out->unitsRead = static_cast<int64_t>(segment.text.size());
      return true;
    }
  }

  return false;
}

void OfflineLivePipelineWorker::attachCommitListener() {
  if (!audioSegmentInputBufferId_.empty() && !textInput_) {
    std::string err;
    audioCommitListenerToken_ = seg_live_add_commit_listener(
      audioSegmentInputBufferId_,
      [this](const std::string &, int, const SegRecord &) {
        waitCv_.notify_all();
      },
      &err
    );
    if (audioCommitListenerToken_ < 0) {
      throw std::runtime_error(err.empty() ? "Failed to attach audio segment commit listener" : err);
    }
  }

  if (textInput_) {
    textCommitListenerToken_ = textInput_->addCommitListener([this](const TextSegment &) {
      waitCv_.notify_all();
    });
  }
}

void OfflineLivePipelineWorker::detachCommitListener() {
  if (!audioSegmentInputBufferId_.empty() && audioCommitListenerToken_ >= 0) {
    seg_live_remove_commit_listener(audioSegmentInputBufferId_, audioCommitListenerToken_);
    audioCommitListenerToken_ = -1;
  }

  if (textInput_ && textCommitListenerToken_ >= 0) {
    textInput_->removeCommitListener(textCommitListenerToken_);
    textCommitListenerToken_ = -1;
  }
}

void OfflineLivePipelineWorker::releaseCursors() {
  if (!audioSegmentInputBufferId_.empty() && audioCursorId_ >= 0) {
    seg_live_release_cursor(audioSegmentInputBufferId_, audioCursorId_);
    audioCursorId_ = -1;
  }

  if (textInput_ && textCursorId_ >= 0) {
    textInput_->releaseSegmentCursor(textCursorId_);
    textCursorId_ = -1;
  }
}

void OfflineLivePipelineWorker::releaseInputs() {
  // release() repeats both after the join: each step runs once (tokens and cursors reset).
  try {
    detachCommitListener();
  } catch (...) {
  }
  try {
    releaseCursors();
  } catch (...) {
  }
  audioInput_.reset();
  textInput_.reset();
}

void OfflineLivePipelineWorker::drainRemainingCommands() {
  while (true) {
    PipelineCommand cmd;
    {
      std::lock_guard<std::mutex> cmdLock(cmdMtx_);
      if (commandQueue_.empty()) {
        return;
      }
      cmd = std::move(commandQueue_.front());
      commandQueue_.pop_front();
    }

    try {
      throw std::runtime_error("Pipeline stopped before command could complete");
    } catch (...) {
      cmd.completion.set_exception(std::current_exception());
    }
  }
}

void OfflineLivePipelineWorker::detachSegmentationEngineSafe(bool flushFinal) {
  bool expected = false;
  if (!segmentationDetached_.compare_exchange_strong(expected, true)) {
    return;
  }
  std::string err;
  seg_engine_detach(attachedSegmentationEngineId_, flushFinal, &err);
}

void OfflineLivePipelineWorker::flushSegmentationEngineIfActive() {
  if (segmentationDetached_.load()) {
    return;
  }
  std::string err;
  seg_engine_flush(attachedSegmentationEngineId_, &err);
}
