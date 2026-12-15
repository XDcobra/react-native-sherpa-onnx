#include "KwsStreamingPipelineWorker.h"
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

NSString *NsUtf8(const std::string &s) {
  NSString *n = [NSString stringWithUTF8String:s.c_str()];
  return n ?: @"";
}
}  // namespace

KwsStreamingPipelineWorker::KwsStreamingPipelineWorker(
    sherpaonnx::SoEngineLease<sherpaonnx::KwsEngineWrapper> wrapper,
    const std::string &streamId,
    std::shared_ptr<PaLiveEntry> inputEntry,
    int inputCursorId,
    std::shared_ptr<TxtLiveEntry> outputEntry,
    int chunkSize)
    : wrapper_(std::move(wrapper)),
      streamId_(streamId),
      inputEntry_(std::move(inputEntry)),
      outputEntry_(std::move(outputEntry)),
      chunkSize_(std::max(1, chunkSize)) {
  cursorId_ = inputCursorId;
  outputs_ = SoLiveOutputs(StartCodesId::Kws)
                 .add(SoInputKind::Text, outputEntry_ ? outputEntry_->bufferId : std::string());
  pipelineId = std::string("kws_") +
      std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count());
}

KwsStreamingPipelineWorker::~KwsStreamingPipelineWorker() {
  sherpaonnx::SoReleaseNoThrow([this] { release(); });
  // A worker that never ran still owns the stream and the engine lease the start handed it (a
  // worker that ran released both at the end of its run).
  if (wrapper_) {
    wrapper_->releaseStream(streamId_);
    wrapper_.reset();
  }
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

void KwsStreamingPipelineWorker::start() {
  running.store(true);
  appendListenerToken_ = inputEntry_->addAppendListener([this]() {
    cv_.notify_one();
  });
  NSLog(@"[SherpaOnnx:kws] worker start pipelineId=%@ chunkSize=%d",
        NsUtf8(pipelineId),
        chunkSize_);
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

void KwsStreamingPipelineWorker::runLoop() {
  try {
    if (!wrapper_) {
      throw std::runtime_error("KWS wrapper is null");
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

      wrapper_->acceptWaveform(
          streamId_, sampleRate, chunk.data(), chunk.size());
      {
        std::lock_guard<std::mutex> sLock(statusMtx_);
        unitsRead_ += (int64_t)chunk.size();
      }

      while (wrapper_->isReady(streamId_)) {
        wrapper_->decode(streamId_);
        // One getResult per decode; commit+reset on hit (same as Android / upstream).
        maybeCommitHit(wrapper_->getResult(streamId_));
      }

      {
        std::lock_guard<std::mutex> sLock(statusMtx_);
        chunksProcessed_++;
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
      error_ = e.what();
      errorCode_ = so_streaming_pipeline_error_code(e, "KWS_OUT_OF_MEMORY", "KWS_INTERNAL_ERROR");
      errorBuffer_ = so_error_buffer_of(e);
    }
  } catch (...) {
    std::lock_guard<std::mutex> sLock(statusMtx_);
    error_ = "Unknown error in KWS pipeline";
    errorCode_ = "KWS_INTERNAL_ERROR";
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
    // The run is over: the engine lease ends, so a re-init or destroy waiting for it goes on.
    wrapper_.reset();
  }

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

  NSLog(@"[SherpaOnnx:kws] worker end pipelineId=%@ hits=%d",
        NsUtf8(pipelineId),
        hitCount_);
}

void KwsStreamingPipelineWorker::maybeCommitHit(
    const sherpaonnx::KwsEngineStreamResult &result) {
  const std::string keyword = TrimCopy(result.keyword);
  if (keyword.empty()) {
    return;
  }

  hitCount_++;
  const int64_t createdAtMs = static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
  NSDictionary *segmentMeta = @{
    @"__segmentReason" : @"endpoint",
    @"__segmentSource" : @"kws_stream",
    @"__segmentCreatedAtMs" : @(createdAtMs),
    // Public meta (survives JS toPublicTextMeta) so onKeyword can filter kws_stream.
    @"source" : @"kws_stream",
    @"keyword" : NsUtf8(keyword),
    @"startUs" : @((double)result.startUs),
  };
  std::string err;
  if (!txt_live_commit_segment(
          outputEntry_,
          keyword,
          result.tokens,
          result.timestampsUs,
          "kws_stream",
          txtMetaJsonFromDict(segmentMeta),
          &err)) {
    throw SoOutputWriteError("Failed to commit keyword segment: " + err);
  }
  {
    std::lock_guard<std::mutex> sLock(statusMtx_);
    unitsWritten_ += (int64_t)keyword.size();
  }
  NSLog(@"[SherpaOnnx:kws] hit pipelineId=%@ keyword=%@",
        NsUtf8(pipelineId),
        NsUtf8(keyword));
  wrapper_->resetStream(streamId_);
}

void KwsStreamingPipelineWorker::autoFlushAndCommit(bool endOfAudio) {
  if (endOfAudio && wrapper_) {
    // Match sherpa-onnx python KWS examples: trailing silence before inputFinished.
    const int sampleRate = wrapper_->getSampleRate();
    const int padSamples =
        std::max(1, static_cast<int>(sampleRate * 0.66f));
    std::vector<float> tail(static_cast<size_t>(padSamples), 0.f);
    wrapper_->acceptWaveform(
        streamId_, sampleRate, tail.data(), tail.size());
    {
      std::lock_guard<std::mutex> sLock(statusMtx_);
      unitsRead_ += padSamples;
    }
    NSLog(@"[SherpaOnnx:kws] tailPad pipelineId=%@ samples=%d sr=%d",
          NsUtf8(pipelineId),
          padSamples,
          sampleRate);
    wrapper_->inputFinished(streamId_);
  }
  while (wrapper_->isReady(streamId_)) {
    wrapper_->decode(streamId_);
    maybeCommitHit(wrapper_->getResult(streamId_));
  }
}

void KwsStreamingPipelineWorker::processCommands() {
  std::lock_guard<std::mutex> lock(cmdMtx_);
  while (!commandQueue_.empty()) {
    auto &cmd = commandQueue_.front();
    switch (cmd.type) {
      case PipelineCommand::Flush: {
        try {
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

void KwsStreamingPipelineWorker::drainRemainingCommands() {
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

void KwsStreamingPipelineWorker::joinThread() {
  if (workerThread_.joinable()) {
    workerThread_.join();
  }
}

void KwsStreamingPipelineWorker::stop() {
  std::call_once(stopOnce_, [this]() {
    running.store(false);
    cv_.notify_one();
    joinThread();
  });
}

std::future<void> KwsStreamingPipelineWorker::flush() {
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

std::future<void> KwsStreamingPipelineWorker::reset() {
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

StreamingPipelineStatus KwsStreamingPipelineWorker::getStatus() {
  std::lock_guard<std::mutex> sLock(statusMtx_);
  return StreamingPipelineStatus{
      running.load(),
      chunksProcessed_,
      unitsRead_,
      unitsWritten_,
      error_,
      errorCode_,
      outputFinalized_.load(),
      errorBuffer_};
}

void KwsStreamingPipelineWorker::release() {
  stop();
}
