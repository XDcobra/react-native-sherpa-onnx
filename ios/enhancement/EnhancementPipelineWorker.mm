#include "EnhancementPipelineWorker.h"
#include "common/SoReleaseNoThrow.h"
#include "LiveInputState.h"
#include "ort/ProviderError.h"
#include <algorithm>
#include <chrono>

EnhancementPipelineWorker::EnhancementPipelineWorker(
  sherpaonnx::SoEngineLease<sherpaonnx::OnlineEnhancementWrapper> wrapper,
  std::shared_ptr<PaLiveEntry> inputEntry,
  int inputCursorId,
  std::shared_ptr<PaLiveEntry> outputEntry
)
  : wrapper_(std::move(wrapper)),
    inputEntry_(std::move(inputEntry)),
    outputEntry_(std::move(outputEntry))
{
  cursorId_ = inputCursorId;
  outputs_ = SoLiveOutputs(StartCodesId::Enhancement)
                 .add(SoInputKind::Audio, outputEntry_ ? outputEntry_->bufferId : std::string());
  pipelineId = std::string("enhancement_") +
    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

EnhancementPipelineWorker::~EnhancementPipelineWorker() {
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

void EnhancementPipelineWorker::start() {
  running.store(true);

  // Register append listener for zero-latency wakeup (token-based)
  appendListenerToken_ = inputEntry_->addAppendListener([this]() {
    cv_.notify_one();
  });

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

void EnhancementPipelineWorker::runLoop() {
  const int chunkSize = wrapper_->getFrameShiftInSamples();
  const int sr = wrapper_->getSampleRate();

  try {
    while (running.load()) {
      // 1. Process pending commands (flush/reset)
      processCommands();

      // 2. Drain input
      auto chunk = inputEntry_->drainCursor(cursorId_, chunkSize);
      if (chunk.empty()) {
        // Finished and read to its end: end normally; released first: fail (LiveInputState.h).
        if (so_live_audio_cursor_done(inputEntry_, cursorId_)) {
          // Input stream ended → auto-flush and stop
          auto flushed = wrapper_->flush();
          if (!flushed.error.empty())
            throw std::runtime_error(sherpa_onnx::RunErrorText(flushed.errorCode, flushed.error));
          if (!flushed.samples.empty()) {
            auto appendResult = outputEntry_->tryAppendSamples(
              flushed.samples.data(),
              flushed.samples.size(),
              sr,
              PaLiveAppendOrigin::pipeline(PaLivePipelineWriter::Enhancement)
            );
            if (appendResult == PaLiveEntry::AppendResult::APPENDED) {
              std::lock_guard<std::mutex> sLock(statusMtx_);
              unitsWritten_ += (int64_t)flushed.samples.size();
            } else {
              endOnRefusedOutput();
            }
          }
          break;
        }
        // Wait for signal from input buffer (zero-latency wakeup)
        std::unique_lock<std::mutex> lock(mtx_);
        cv_.wait_for(lock, std::chrono::milliseconds(10));
        continue;
      }

      // 3. Denoise and write to output
      auto denoised = wrapper_->runSamples(chunk, sr);
      if (!denoised.error.empty())
        throw std::runtime_error(sherpa_onnx::RunErrorText(denoised.errorCode, denoised.error));
      auto appendResult = outputEntry_->tryAppendSamples(
        denoised.samples.data(),
        denoised.samples.size(),
        sr,
        PaLiveAppendOrigin::pipeline(PaLivePipelineWriter::Enhancement)
      );
      if (appendResult == PaLiveEntry::AppendResult::BUFFER_FINALIZED) {
        endOnRefusedOutput();
        break;
      }

      {
        std::lock_guard<std::mutex> sLock(statusMtx_);
        unitsRead_ += (int64_t)chunk.size();
        unitsWritten_ += (int64_t)denoised.samples.size();
        chunksProcessed_++;
      }
    }
  } catch (const std::exception &e) {
    std::lock_guard<std::mutex> sLock(statusMtx_);
    error_ = e.what();
    errorCode_ = so_streaming_pipeline_error_code(e, "ENHANCEMENT_OUT_OF_MEMORY", "ENHANCEMENT_FAILED");
    errorBuffer_ = so_error_buffer_of(e);
  } catch (...) {
    std::lock_guard<std::mutex> sLock(statusMtx_);
    error_ = "Unknown error in enhancement pipeline";
    errorCode_ = "ENHANCEMENT_FAILED";
  }

  // Cleanup
  inputEntry_->releaseCursor(cursorId_);
  cursorId_ = -1;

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
    std::lock_guard<std::mutex> lock(cmdMtx_);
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
}

void EnhancementPipelineWorker::processCommands() {
  std::lock_guard<std::mutex> lock(cmdMtx_);
  while (!commandQueue_.empty()) {
    auto &cmd = commandQueue_.front();
    switch (cmd.type) {
      case PipelineCommand::Flush: {
        try {
          auto flushed = wrapper_->flush();
          if (!flushed.error.empty())
            throw std::runtime_error(sherpa_onnx::RunErrorText(flushed.errorCode, flushed.error));
          if (!flushed.samples.empty()) {
            auto appendResult = outputEntry_->tryAppendSamples(
              flushed.samples.data(),
              flushed.samples.size(),
              wrapper_->getSampleRate(),
              PaLiveAppendOrigin::pipeline(PaLivePipelineWriter::Enhancement)
            );
            if (appendResult == PaLiveEntry::AppendResult::APPENDED) {
              std::lock_guard<std::mutex> sLock(statusMtx_);
              unitsWritten_ += (int64_t)flushed.samples.size();
            } else {
              endOnRefusedOutput();
            }
          }
          cmd.completion.set_value();
        } catch (...) {
          cmd.completion.set_exception(std::current_exception());
        }
        break;
      }
      case PipelineCommand::Reset: {
        try {
          wrapper_->reset();
          cmd.completion.set_value();
        } catch (...) {
          cmd.completion.set_exception(std::current_exception());
        }
        break;
      }
    }
    commandQueue_.pop_front();
  }
}

void EnhancementPipelineWorker::drainRemainingCommands() {
  std::lock_guard<std::mutex> lock(cmdMtx_);
  while (!commandQueue_.empty()) {
    auto &cmd = commandQueue_.front();
    try {
      cmd.completion.set_value();
    } catch (...) {
    }
    commandQueue_.pop_front();
  }
}

void EnhancementPipelineWorker::joinThread() {
  if (workerThread_.joinable()) {
    workerThread_.join();
  }
}

// Fix C1+C2: std::call_once prevents double-join and ensures join even after auto-stop
void EnhancementPipelineWorker::stop() {
  std::call_once(stopOnce_, [this]() {
    running.store(false);
    cv_.notify_one();
    joinThread();
  });
}

std::future<void> EnhancementPipelineWorker::flush() {
  PipelineCommand cmd;
  cmd.type = PipelineCommand::Flush;
  auto future = cmd.completion.get_future();
  {
    std::lock_guard<std::mutex> lock(cmdMtx_);
    if (!running.load()) {
      try {
        cmd.completion.set_value();
      } catch (...) {
      }
      return future;
    }
    commandQueue_.push_back(std::move(cmd));
  }
  cv_.notify_one();
  return future;
}

std::future<void> EnhancementPipelineWorker::reset() {
  PipelineCommand cmd;
  cmd.type = PipelineCommand::Reset;
  auto future = cmd.completion.get_future();
  {
    std::lock_guard<std::mutex> lock(cmdMtx_);
    if (!running.load()) {
      try {
        cmd.completion.set_value();
      } catch (...) {
      }
      return future;
    }
    commandQueue_.push_back(std::move(cmd));
  }
  cv_.notify_one();
  return future;
}

// Fix W1: read status counters + error under statusMtx_
StreamingPipelineStatus EnhancementPipelineWorker::getStatus() {
  std::lock_guard<std::mutex> sLock(statusMtx_);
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

void EnhancementPipelineWorker::endOnRefusedOutput() {
  bool finalized = false;
  SoError gone = outputs_.look(&finalized);
  if (gone) {
    std::lock_guard<std::mutex> sLock(statusMtx_);
    so_set_output_gone_failure(gone, &error_, &errorCode_, &errorBuffer_);
  } else {
    // Finalized (or a refusal that found the output still recording: as before, a normal end).
    outputFinalized_.store(true);
  }
  running.store(false);
}

void EnhancementPipelineWorker::release() {
  stop();
}
