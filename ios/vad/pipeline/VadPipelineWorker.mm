#include "VadPipelineWorker.h"
#include "common/SoReleaseNoThrow.h"
#include "LiveInputState.h"

#include "SegmentRegistry.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace {
std::string MakePipelineId() {
  return std::string("vad_") +
    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}
} // namespace

VadPipelineWorker::VadPipelineWorker(
  const std::string &instanceId,
  std::shared_ptr<PaLiveEntry> inputEntry,
  int inputCursorId,
  Config config,
  EventEmitter emitEvent
)
  : instanceId_(instanceId),
    inputEntry_(std::move(inputEntry)),
    config_(std::move(config)),
    emitEvent_(std::move(emitEvent))
{
  cursorId_ = inputCursorId;
  outputs_ = SoLiveOutputs(StartCodesId::Vad).add(SoInputKind::Segment, config_.segmentOutBufferId);
  config_.chunkSize = std::max(1, config_.chunkSize);
  config_.sampleRate = std::max(1, config_.sampleRate);
  pipelineId = MakePipelineId();
}

VadPipelineWorker::~VadPipelineWorker() {
  sherpaonnx::SoReleaseNoThrow([this] { release(); });
  // A worker that never ran still owns the cursor the start handed it.
  if (cursorId_ >= 0 && inputEntry_) {
    inputEntry_->releaseCursor(cursorId_);
    cursorId_ = -1;
  }
  // A worker whose run loop never ended (start failed after it registered) still has its
  // listener, which would call into a destroyed worker.
  if (appendListenerToken_ >= 0 && inputEntry_) {
    inputEntry_->removeAppendListener(appendListenerToken_);
    appendListenerToken_ = -1;
  }
}

void VadPipelineWorker::start() {
  if (!config_.engine) {
    throw std::runtime_error("VAD runtime is not initialized");
  }
  config_.engine->reset();
  running.store(true);
  appendListenerToken_ = inputEntry_->addAppendListener([this]() {
    cv_.notify_one();
  });

  emit("pipeline.started");
  try {
    workerThread_ = std::thread([this]() { runLoop(); });
  } catch (...) {
    // The loop never ran: not running, no listener left behind; the original failure wins.
    running.store(false);
    try {
      inputEntry_->removeAppendListener(appendListenerToken_);
    } catch (...) {
    }
    appendListenerToken_ = -1;
    throw;
  }
}

void VadPipelineWorker::runLoop() {
  try {
    while (running.load()) {
      processCommands();

      auto chunk = inputEntry_->drainCursor(cursorId_, config_.chunkSize);
      if (chunk.empty()) {
        // Finished and read to its end: end normally; released first: fail (LiveInputState.h).
        if (so_live_audio_cursor_done(inputEntry_, cursorId_)) {
          flushInternal();
          break;
        }
        std::unique_lock<std::mutex> lock(waitMutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(10));
        continue;
      }

      processChunk(chunk);
    }

    emitCompleted();
  } catch (const std::exception &e) {
    // A refused write: a finalized output ends the pipeline normally, a released one fails it.
    SoError gone;
    const SoOutputRefusal refusal = so_output_refusal(e, outputs_, &gone);
    if (refusal == SoOutputRefusal::Finalized) {
      outputFinalized_.store(true);
      // An output finalized under the pipeline ends it normally: the summary is sent like after
      // any other normal end, so the JS handle does not wait for it.
      try {
        emitCompleted();
      } catch (...) {
      }
    } else {
      std::string error;
      std::string errorCode;
      {
        std::lock_guard<std::mutex> lock(statusMutex_);
        if (refusal == SoOutputRefusal::Gone) {
          so_set_output_gone_failure(gone, &error_, &errorCode_, &errorBuffer_);
        } else {
          error_ = e.what();
          errorCode_ = so_streaming_pipeline_error_code(e, "VAD_OUT_OF_MEMORY", "VAD_INTERNAL_ERROR");
          errorBuffer_ = so_error_buffer_of(e);
        }
        error = error_;
        errorCode = errorCode_;
      }
      std::unordered_map<std::string, std::string> strings{{"error", error}, {"errorCode", errorCode}};
      const std::string provider = so_error_provider_name(errorCode, error);
      if (!provider.empty()) strings["errorProvider"] = provider;
      emit("pipeline.error", {}, strings);
    }
  } catch (...) {
    {
      std::lock_guard<std::mutex> lock(statusMutex_);
      error_ = "Unknown VAD pipeline error";
      errorCode_ = "VAD_INTERNAL_ERROR";
    }
    emit("pipeline.error", {}, {{"error", "Unknown VAD pipeline error"}, {"errorCode", "VAD_INTERNAL_ERROR"}});
  }

  if (cursorId_ >= 0) {
    inputEntry_->releaseCursor(cursorId_);
    cursorId_ = -1;
  }
  if (appendListenerToken_ >= 0) {
    inputEntry_->removeAppendListener(appendListenerToken_);
    appendListenerToken_ = -1;
  }
  // The run is over: drop the input so a released buffer's storage is freed now, not when the
  // worker object goes (only this thread used it; the destructor runs after the join).
  inputEntry_.reset();

  // Drain leftovers under the same lock as flush/reset enqueue, then clear running.
  {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    while (!commandQueue_.empty()) {
      auto &cmd = commandQueue_.front();
      try {
        cmd.completion.set_value();
      } catch (...) {
      }
      commandQueue_.pop_front();
    }
    running.store(false);
  }
  // No command can reach the engine any more: the lease ends with the run, so a re-init or
  // destroy of the id waiting for it goes on (the worker object may stay for its status).
  config_.engine.reset();
}

void VadPipelineWorker::emitCompleted() {
  emit(
    "pipeline.completed",
    {
      {"chunksProcessed", static_cast<double>(chunksProcessed_)},
      {"unitsRead", static_cast<double>(unitsRead_)},
      {"unitsWritten", static_cast<double>(unitsWritten_)},
      {"segmentCount", static_cast<double>(segmentCount_)},
      {"speechDurationUs", static_cast<double>(speechDurationUs_)},
    }
  );
}

void VadPipelineWorker::processChunk(const std::vector<float> &chunk) {
  if (chunk.empty()) {
    return;
  }
  // VAD-only rule:
  // VAD model compute is sensitive to undersized chunks from live mic scheduling.
  // We normalize arbitrary buffer reads into fixed VAD frames before runtime input.
  pendingVadSamples_.insert(pendingVadSamples_.end(), chunk.begin(), chunk.end());
  const int frameSize = std::max(1, config_.vadFrameSize);
  while ((int)pendingVadSamples_.size() >= frameSize) {
    config_.engine->acceptWaveform(
      pendingVadSamples_.data(),
      frameSize
    );
    const bool detected = config_.engine->isSpeechDetected();
    const bool prior = speechDetected_.exchange(detected);
    if (prior != detected) {
      emit("vad.stateChanged", {}, {}, {{"isSpeechDetected", detected}});
    }
    appendDetectedSegments();
    pendingVadSamples_.erase(
      pendingVadSamples_.begin(),
      pendingVadSamples_.begin() + frameSize
    );
  }
  {
    std::lock_guard<std::mutex> lock(statusMutex_);
    chunksProcessed_++;
    unitsRead_ += static_cast<int64_t>(chunk.size());
  }

  emit(
    "pipeline.progress",
    {
      {"chunksProcessed", static_cast<double>(chunksProcessed_)},
      {"unitsRead", static_cast<double>(unitsRead_)},
      {"unitsWritten", static_cast<double>(unitsWritten_)},
      {"queueDepth", static_cast<double>(queueDepth_.load())},
    }
  );
}

void VadPipelineWorker::flushInternal() {
  if (!pendingVadSamples_.empty()) {
    // The detector keeps a partial window. The flush adds it to an open segment; without one
    // the engine wrapper scores it in a zero-padded window (positions clamped to the real input).
    config_.engine->acceptWaveform(
      pendingVadSamples_.data(),
      static_cast<int32_t>(pendingVadSamples_.size())
    );
    pendingVadSamples_.clear();
  }
  config_.engine->flush();
  appendDetectedSegments();
  emit("pipeline.flushed");
}

void VadPipelineWorker::appendDetectedSegments() {
  const auto segments = config_.engine->popSegments();
  for (const auto &segment : segments) {
    std::string segmentId;
    int segmentIndex = -1;
    std::string error;
    const bool ok = seg_live_append_segment(
      config_.segmentOutBufferId,
      "speech",
      config_.sourceAudioBufferId,
      sherpaonnx::VadPositionToSegmentSample(segment.startSample),
      sherpaonnx::VadPositionToSegmentSample(segment.endSample),
      config_.sampleRate,
      segment.durationUs,
      true,
      1.0,
      "{\"source\":\"vad\",\"engine\":\"vad\",\"decision\":\"model\"}",
      &segmentId,
      &segmentIndex,
      &error
    );
    if (!ok) {
      throw SoOutputWriteError(
        error.empty() ? "Failed to append live VAD segment" : error
      );
    }
    {
      std::lock_guard<std::mutex> lock(statusMutex_);
      unitsWritten_++;
      segmentCount_++;
      speechDurationUs_ += segment.durationUs;
    }
  }
}

void VadPipelineWorker::processCommands() {
  std::lock_guard<std::mutex> lock(cmdMutex_);
  while (!commandQueue_.empty()) {
    auto &cmd = commandQueue_.front();
    queueDepth_.fetch_sub(1);
    if (cmd.type == PipelineCommand::Flush) {
      try {
        flushInternal();
        cmd.completion.set_value();
      } catch (...) {
        cmd.completion.set_exception(std::current_exception());
      }
    } else {
      try {
        config_.engine->reset();
        speechDetected_.store(false);
        {
          std::lock_guard<std::mutex> sLock(statusMutex_);
          chunksProcessed_ = 0;
          unitsRead_ = 0;
          unitsWritten_ = 0;
          segmentCount_ = 0;
          speechDurationUs_ = 0;
          error_.clear();
        }
        cmd.completion.set_value();
      } catch (...) {
        cmd.completion.set_exception(std::current_exception());
      }
    }
    commandQueue_.pop_front();
  }
}

void VadPipelineWorker::drainRemainingCommands() {
  std::lock_guard<std::mutex> lock(cmdMutex_);
  while (!commandQueue_.empty()) {
    auto &cmd = commandQueue_.front();
    try {
      cmd.completion.set_value();
    } catch (...) {
    }
    commandQueue_.pop_front();
  }
}

void VadPipelineWorker::stop() {
  std::call_once(stopOnce_, [this]() {
    running.store(false);
    cv_.notify_one();
    if (workerThread_.joinable()) {
      workerThread_.join();
    }
  });
}

std::future<void> VadPipelineWorker::flush() {
  PipelineCommand cmd;
  cmd.type = PipelineCommand::Flush;
  auto future = cmd.completion.get_future();
  {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    if (!running.load()) {
      try {
        cmd.completion.set_value();
      } catch (...) {
      }
      return future;
    }
    commandQueue_.push_back(std::move(cmd));
  }
  queueDepth_.fetch_add(1);
  cv_.notify_one();
  return future;
}

std::future<void> VadPipelineWorker::reset() {
  PipelineCommand cmd;
  cmd.type = PipelineCommand::Reset;
  auto future = cmd.completion.get_future();
  {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    if (!running.load()) {
      try {
        cmd.completion.set_value();
      } catch (...) {
      }
      return future;
    }
    commandQueue_.push_back(std::move(cmd));
  }
  queueDepth_.fetch_add(1);
  cv_.notify_one();
  return future;
}

StreamingPipelineStatus VadPipelineWorker::getStatus() {
  std::lock_guard<std::mutex> lock(statusMutex_);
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

void VadPipelineWorker::release() {
  stop();
}

bool VadPipelineWorker::isSpeechDetectedNow() const {
  return speechDetected_.load();
}

int VadPipelineWorker::queueDepthNow() const {
  return queueDepth_.load();
}

int64_t VadPipelineWorker::segmentCountNow() const {
  std::lock_guard<std::mutex> lock(statusMutex_);
  return segmentCount_;
}

int64_t VadPipelineWorker::speechDurationUsNow() const {
  std::lock_guard<std::mutex> lock(statusMutex_);
  return speechDurationUs_;
}

void VadPipelineWorker::emit(
  const std::string &type,
  const std::unordered_map<std::string, double> &numbers,
  const std::unordered_map<std::string, std::string> &strings,
  const std::unordered_map<std::string, bool> &flags
) {
  if (!emitEvent_) {
    return;
  }
  emitEvent_(type, numbers, strings, flags);
}
