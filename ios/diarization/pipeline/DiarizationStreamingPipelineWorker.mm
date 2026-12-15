#include "DiarizationStreamingPipelineWorker.h"
#include "common/SoReleaseNoThrow.h"
#include "LiveInputState.h"
#include "ort/ProviderError.h"
#include "SegmentRegistry.h"

#include <chrono>
#include <cmath>

DiarizationStreamingPipelineWorker::DiarizationStreamingPipelineWorker(
    sherpaonnx::SoEngineLease<sherpaonnx::StreamingDiarizationWrapper> wrapper,
    const std::string &instanceId,
    std::shared_ptr<PaLiveEntry> inputEntry,
    int inputCursorId,
    Config config,
    EventEmitter emitEvent)
    : wrapper_(std::move(wrapper)),
      instanceId_(instanceId),
      inputEntry_(std::move(inputEntry)),
      config_(std::move(config)),
      emitEvent_(std::move(emitEvent)) {
  cursorId_ = inputCursorId;
  outputs_ = SoLiveOutputs(StartCodesId::Diarization)
                 .add(SoInputKind::Segment, config_.segmentOutBufferId);
}

DiarizationStreamingPipelineWorker::~DiarizationStreamingPipelineWorker() {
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

void DiarizationStreamingPipelineWorker::start() {
  if (running.load()) {
    return;
  }

  wrapper_->reset();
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

void DiarizationStreamingPipelineWorker::stop() {
  // Concurrent stop/release callers must not join the same thread twice: the second waits here.
  std::lock_guard<std::mutex> stopLock(stopMutex_);
  running.store(false);
  cv_.notify_all();
  if (workerThread_.joinable()) {
    workerThread_.join();
  }
}

void DiarizationStreamingPipelineWorker::release() {
  stop();
  drainRemainingCommands();
}

std::future<void> DiarizationStreamingPipelineWorker::flush() {
  auto cmd = std::make_unique<Cmd>();
  cmd->type = Cmd::FLUSH;
  auto fut = cmd->done.get_future();
  {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    if (!running.load()) {
      try {
        cmd->done.set_value();
      } catch (...) {
      }
      return fut;
    }
    cmdQueue_.push_back(std::move(cmd));
  }
  cv_.notify_one();
  return fut;
}

std::future<void> DiarizationStreamingPipelineWorker::reset() {
  auto cmd = std::make_unique<Cmd>();
  cmd->type = Cmd::RESET;
  auto fut = cmd->done.get_future();
  {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    if (!running.load()) {
      try {
        cmd->done.set_value();
      } catch (...) {
      }
      return fut;
    }
    cmdQueue_.push_back(std::move(cmd));
  }
  cv_.notify_one();
  return fut;
}

StreamingPipelineStatus DiarizationStreamingPipelineWorker::getStatus() {
  std::lock_guard<std::mutex> lock(statusMutex_);
  StreamingPipelineStatus status;
  status.isRunning = running.load();
  status.chunksProcessed = chunksProcessed_;
  status.unitsRead = unitsRead_;
  status.unitsWritten = unitsWritten_;
  status.error = error_;
  status.errorCode = errorCode_;
  status.outputFinalized = outputFinalized_.load();
  status.errorBuffer = errorBuffer_;
  return status;
}

void DiarizationStreamingPipelineWorker::emit(
    const std::string &type,
    const std::unordered_map<std::string, double> &numeric,
    const std::unordered_map<std::string, std::string> &text,
    const std::unordered_map<std::string, bool> &boolean) {
  if (emitEvent_) {
    emitEvent_(type, numeric, text, boolean);
  }
}

void DiarizationStreamingPipelineWorker::runLoop() {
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

    emit(
      "pipeline.completed",
      {
        {"chunksProcessed", static_cast<double>(chunksProcessed_)},
        {"unitsRead", static_cast<double>(unitsRead_)},
        {"unitsWritten", static_cast<double>(unitsWritten_)},
        {"segmentCount", static_cast<double>(segmentCount_)},
      }
    );
  } catch (const std::exception &e) {
    // A refused write: a finalized output ends the pipeline normally, a released one fails it.
    SoError gone;
    const SoOutputRefusal refusal = so_output_refusal(e, outputs_, &gone);
    if (refusal == SoOutputRefusal::Finalized) {
      outputFinalized_.store(true);
    } else {
      std::string error;
      std::string errorCode;
      {
        std::lock_guard<std::mutex> lock(statusMutex_);
        if (refusal == SoOutputRefusal::Gone) {
          so_set_output_gone_failure(gone, &error_, &errorCode_, &errorBuffer_);
        } else {
          error_ = e.what();
          errorCode_ = so_streaming_pipeline_error_code(e, "DIARIZATION_OUT_OF_MEMORY", "DIARIZATION_FAILED");
          errorBuffer_ = so_error_buffer_of(e);
        }
        error = error_;
        errorCode = errorCode_;
      }
      emit("pipeline.error", {}, {{"error", error}, {"errorCode", errorCode}});
    }
  } catch (...) {
    {
      std::lock_guard<std::mutex> lock(statusMutex_);
      error_ = "Unknown diarization pipeline error";
      errorCode_ = "DIARIZATION_FAILED";
    }
    emit("pipeline.error", {}, {{"error", "Unknown diarization pipeline error"}, {"errorCode", "DIARIZATION_FAILED"}});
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
  // The run is over: the engine lease ends, so a re-init or destroy waiting for it goes on.
  wrapper_.reset();

  {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    while (!cmdQueue_.empty()) {
      auto cmd = std::move(cmdQueue_.front());
      cmdQueue_.pop_front();
      try {
        cmd->done.set_value();
      } catch (...) {
      }
    }
    running.store(false);
  }
}

void DiarizationStreamingPipelineWorker::processChunk(const std::vector<float> &chunk) {
  if (chunk.empty()) {
    return;
  }

  {
    std::lock_guard<std::mutex> lock(statusMutex_);
    chunksProcessed_++;
    unitsRead_ += static_cast<int64_t>(chunk.size());
  }

  auto res = wrapper_->feed(chunk.data(), chunk.size());
  if (!res.success) {
    throw std::runtime_error(sherpa_onnx::RunErrorText(
        res.errorCode, res.error.empty() ? "Streaming diarization feed failed" : res.error));
  }

  handleSegments(res.segments);
}

void DiarizationStreamingPipelineWorker::flushInternal() {
  auto res = wrapper_->flush();
  if (!res.success) {
    throw std::runtime_error(sherpa_onnx::RunErrorText(
        res.errorCode, res.error.empty() ? "Streaming diarization flush failed" : res.error));
  }

  handleSegments(res.segments);
}

void DiarizationStreamingPipelineWorker::handleSegments(
    const std::vector<sherpaonnx::StreamingDiarizationSegmentDto> &segments) {
  if (segments.empty()) return;

  const int sampleRate = config_.sampleRate > 0 ? config_.sampleRate : 16000;

  for (const auto &seg : segments) {
    int startSample = static_cast<int>(std::round(seg.start * sampleRate));
    int endSample = static_cast<int>(std::round(seg.end * sampleRate));
    const int64_t durationUs =
        seg_frames_to_us(static_cast<int64_t>(endSample) - startSample, sampleRate);

    std::string payloadJson =
        "{\"source\":\"diarization\",\"speaker\":" + std::to_string(seg.speaker) + "}";

    std::string err;
    bool ok = seg_live_append_segment(
        config_.segmentOutBufferId,
        "diarization",
        config_.sourceAudioBufferId,
        startSample,
        endSample,
        sampleRate,
        durationUs,
        false,
        0.0,
        payloadJson,
        nullptr,
        nullptr,
        &err);

    if (ok) {
      std::lock_guard<std::mutex> lock(statusMutex_);
      segmentCount_++;
      unitsWritten_++;
    } else {
      // Refused: finalized (ends normally), released (fails) or another failure (fails), as
      // every other output and Android.
      throw SoOutputWriteError(err.empty() ? "Failed to append diarization segment" : err);
    }
  }
}

void DiarizationStreamingPipelineWorker::processCommands() {
  std::deque<std::unique_ptr<Cmd>> cmds;
  {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    cmds.swap(cmdQueue_);
  }

  for (auto &cmd : cmds) {
    try {
      if (cmd->type == Cmd::FLUSH) {
        flushInternal();
      } else if (cmd->type == Cmd::RESET) {
        wrapper_->reset();
      }
      cmd->done.set_value();
    } catch (...) {
      cmd->done.set_exception(std::current_exception());
    }
  }
}

void DiarizationStreamingPipelineWorker::drainRemainingCommands() {
  std::deque<std::unique_ptr<Cmd>> cmds;
  {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    cmds.swap(cmdQueue_);
  }
  for (auto &cmd : cmds) {
    cmd->done.set_value();
  }
}
