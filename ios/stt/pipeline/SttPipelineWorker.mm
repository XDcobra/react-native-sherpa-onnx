#include "SttPipelineWorker.h"
#include "common/SoReleaseNoThrow.h"
#include "LiveInputState.h"
#import <Foundation/Foundation.h>
#include "TxtMetaBridge.h"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <stdexcept>
#include <vector>

namespace {
std::string TrimCopy(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
  return s.substr(a, b - a);
}
std::string PreviewForLog(const std::string &s, size_t maxChars = 96) {
  std::string t = TrimCopy(s);
  if (t.size() <= maxChars) return t;
  return t.substr(0, maxChars) + "…";
}
NSString *NsUtf8(const std::string &s) {
  NSString *n = [NSString stringWithUTF8String:s.c_str()];
  return n ?: @"";
}
}  // namespace

SttPipelineWorker::SttPipelineWorker(
  sherpaonnx::SoEngineLease<sherpaonnx::OnlineSttWrapper> engine,
  const std::string &streamId,
  std::shared_ptr<PaLiveEntry> inputEntry,
  int inputCursorId,
  std::shared_ptr<TxtLiveEntry> outputEntry,
  int chunkSize
)
  : engine_(std::move(engine)),
    wrapper_(engine_.get()),
    streamId_(streamId),
    inputEntry_(std::move(inputEntry)),
    outputEntry_(std::move(outputEntry)),
    chunkSize_(std::max(1, chunkSize))
{
  cursorId_ = inputCursorId;
  outputs_ = SoLiveOutputs(StartCodesId::Stt)
                 .add(SoInputKind::Text, outputEntry_ ? outputEntry_->bufferId : std::string());
  pipelineId = std::string("stt_") +
    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

SttPipelineWorker::~SttPipelineWorker() {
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

void SttPipelineWorker::start() {
  running.store(true);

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

void SttPipelineWorker::runLoop() {
  try {
    if (!wrapper_) {
      throw std::runtime_error("STT wrapper is null");
    }

    const int sampleRate = wrapper_->getSampleRate();

    while (running.load()) {
      processCommands();

      auto chunk = inputEntry_->drainCursor(cursorId_, chunkSize_);
      if (chunk.empty()) {
        // Finished and read to its end: end normally; released first: fail (LiveInputState.h).
        if (so_live_audio_cursor_done(inputEntry_, cursorId_)) {
          autoFlushAndCommit(true);
          break;
        }
        std::unique_lock<std::mutex> lock(mtx_);
        cv_.wait_for(lock, std::chrono::milliseconds(10));
        continue;
      }

      wrapper_->acceptWaveform(streamId_, sampleRate, chunk.data(), chunk.size());
      {
        std::lock_guard<std::mutex> sLock(statusMtx_);
        unitsRead_ += (int64_t)chunk.size();
      }

      while (wrapper_->isReady(streamId_)) {
        wrapper_->decode(streamId_);
      }

      {
        std::lock_guard<std::mutex> sLock(statusMtx_);
        chunksProcessed_++;
      }

      auto result = wrapper_->getResult(streamId_);

      if (!result.text.empty()) {
        if (dbgFirstHypothesis_.empty()) dbgFirstHypothesis_ = result.text;
      }

      if (!result.text.empty()) {
        std::string err;
        if (!txt_live_write_partial(outputEntry_, result.text, &err)) {
          throw SoOutputWriteError("Failed to write partial text: " + err);
        }
      }

      if (wrapper_->isEndpoint(streamId_)) {
        if (!result.text.empty()) {
          dbgEndpointCommits_++;
          const int64_t createdAtMs =
            static_cast<int64_t>(
              std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()
              ).count()
            );
          NSDictionary *segmentMeta = @{
            @"__segmentReason": @"endpoint",
            @"__segmentSource": @"segmentation_engine",
            @"__segmentCreatedAtMs": @(createdAtMs),
          };
          std::string err;
          if (!txt_live_commit_segment(
                outputEntry_,
                result.text,
                result.tokens,
                result.timestampsUs,
                "stt_stream",
                txtMetaJsonFromDict(segmentMeta),
                &err,
                result.startTimeUs
              )) {
            throw SoOutputWriteError("Failed to commit text segment: " + err);
          }
          {
            std::lock_guard<std::mutex> sLock(statusMtx_);
            unitsWritten_ += (int64_t)result.text.size();
          }
          if (!txt_live_write_partial(outputEntry_, "", &err)) {
            throw SoOutputWriteError("Failed to clear partial text: " + err);
          }
        }
        wrapper_->resetStream(streamId_);
      }
    }
  } catch (const std::exception &e) {
    // A refused write: a finalized output ends the pipeline normally, a released one fails it.
    SoError gone;
    const SoOutputRefusal refusal = so_output_refusal(e, outputs_, &gone);
    std::lock_guard<std::mutex> sLock(statusMtx_);
    if (refusal == SoOutputRefusal::Finalized) {
      outputFinalized_.store(true);
    } else if (refusal == SoOutputRefusal::Gone) {
      so_set_output_gone_failure(gone, &error_, &errorCode_, &errorBuffer_);
    } else {
      // A decode that failed off cpu arrives as `STT_PROVIDER_FAILED: ...` from the wrapper.
      error_ = e.what();
      errorCode_ = so_streaming_pipeline_error_code(e, "STT_OUT_OF_MEMORY", "STT_TRANSCRIBE_FAILED");
      errorBuffer_ = so_error_buffer_of(e);
    }
  } catch (...) {
    std::lock_guard<std::mutex> sLock(statusMtx_);
    error_ = "Unknown error in STT pipeline";
    errorCode_ = "STT_INTERNAL_ERROR";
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

  if (wrapper_) {
    wrapper_->releaseStream(streamId_);
  }
  // No command can reach the recognizer any more: the lease ends with the run, so a re-init or
  // destroy of the id waiting for it goes on (the worker object may stay for its status).
  wrapper_ = nullptr;
  engine_.reset();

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

void SttPipelineWorker::autoFlushAndCommit(bool endOfAudio) {
  // At end of audio, zeros go in first: InputFinished does not pad, so a short input would
  // never fill one encoder chunk and a longer one would lose its last partial chunk. The
  // padding is not counted in unitsRead_. A mid-stream flush is never padded.
  size_t tailPadSamples = 0;
  if (endOfAudio && wrapper_) {
    tailPadSamples = wrapper_->tailPadSamples();
    if (tailPadSamples > 0) {
      const std::vector<float> tail(tailPadSamples, 0.f);
      wrapper_->acceptWaveform(streamId_, wrapper_->getSampleRate(), tail.data(), tail.size());
    }
    wrapper_->inputFinished(streamId_);
  }
  int tailDecodePasses = 0;
  while (wrapper_->isReady(streamId_)) {
    wrapper_->decode(streamId_);
    tailDecodePasses++;
  }

  auto result = wrapper_->getResult(streamId_);
  if (endOfAudio) {
    // The padding is silence: a token timestamp past the real input end (relative to the segment start) is clamped to it.
    int64_t unitsForClamp = 0;
    {
      std::lock_guard<std::mutex> sLock(statusMtx_);
      unitsForClamp = unitsRead_;
    }
    sherpaonnx::ClampTimestampsToInputEnd(result.timestampsUs, unitsForClamp,
                                          wrapper_->getSampleRate(), result.startTimeUs);
  }
  if (endOfAudio) {
    const std::string &ft = dbgFirstHypothesis_;
    const std::string &rt = result.text;
    const std::string ftTrim = TrimCopy(ft);
    const std::string rtTrim = TrimCopy(rt);
    const bool finalExtendsFirstOpening =
      !ftTrim.empty() && rtTrim.size() >= ftTrim.size() &&
      rtTrim.compare(0, ftTrim.size(), ftTrim) == 0;
    int64_t chunksSnap = 0;
    int64_t unitsSnap = 0;
    {
      std::lock_guard<std::mutex> sLock(statusMtx_);
      chunksSnap = chunksProcessed_;
      unitsSnap = unitsRead_;
    }
    NSLog(
      @"[SherpaOnnx:SttPipelineWorker] sessionEnd {pipelineId=%@, unitsRead=%lld, chunks=%lld, endpointCommits=%d, tailPadSamples=%zu, tailDecodePasses=%d, firstHypLen=%zu, finalLen=%zu, finalExtendsFirst=%d, preview=%@}",
      NsUtf8(pipelineId),
      (long long)unitsSnap,
      (long long)chunksSnap,
      dbgEndpointCommits_,
      tailPadSamples,
      tailDecodePasses,
      ft.size(),
      rt.size(),
      finalExtendsFirstOpening ? 1 : 0,
      NsUtf8(PreviewForLog(rt, 80)));
  }

  if (!result.text.empty()) {
    const int64_t createdAtMs =
      static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch()
        ).count()
      );
    NSDictionary *segmentMeta = @{
      @"__segmentReason": @"endpoint",
      @"__segmentSource": @"segmentation_engine",
      @"__segmentCreatedAtMs": @(createdAtMs),
    };
    std::string err;
    if (!txt_live_commit_segment(
          outputEntry_,
          result.text,
          result.tokens,
          result.timestampsUs,
          "stt_stream",
          txtMetaJsonFromDict(segmentMeta),
          &err,
          result.startTimeUs
        )) {
      throw SoOutputWriteError("Failed to commit flushed text segment: " + err);
    }

    {
      std::lock_guard<std::mutex> sLock(statusMtx_);
      unitsWritten_ += (int64_t)result.text.size();
    }

    if (!txt_live_write_partial(outputEntry_, "", &err)) {
      throw SoOutputWriteError("Failed to clear partial text after flush: " + err);
    }
  }
}

void SttPipelineWorker::processCommands() {
  std::lock_guard<std::mutex> lock(cmdMtx_);
  while (!commandQueue_.empty()) {
    auto &cmd = commandQueue_.front();
    switch (cmd.type) {
      case PipelineCommand::Flush: {
        try {
          // Do not call inputFinished — more audio may still arrive.
          autoFlushAndCommit(false);
          cmd.completion.set_value();
        } catch (...) {
          cmd.completion.set_exception(std::current_exception());
        }
        break;
      }
      case PipelineCommand::Reset: {
        try {
          wrapper_->resetStream(streamId_);
          std::string err;
          if (!txt_live_write_partial(outputEntry_, "", &err)) {
            throw SoOutputWriteError("Failed to clear partial text during reset: " + err);
          }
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

void SttPipelineWorker::drainRemainingCommands() {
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

void SttPipelineWorker::joinThread() {
  if (workerThread_.joinable()) {
    workerThread_.join();
  }
}

void SttPipelineWorker::stop() {
  std::call_once(stopOnce_, [this]() {
    running.store(false);
    cv_.notify_one();
    joinThread();
  });
}

std::future<void> SttPipelineWorker::flush() {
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

std::future<void> SttPipelineWorker::reset() {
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

StreamingPipelineStatus SttPipelineWorker::getStatus() {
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

void SttPipelineWorker::release() {
  stop();
}
