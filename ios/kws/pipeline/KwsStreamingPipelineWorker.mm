#include "KwsStreamingPipelineWorker.h"
#include "common/SoReleaseNoThrow.h"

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
    : SoAudioStreamingWorker({"KWS_OUT_OF_MEMORY", "KWS_INTERNAL_ERROR",
                              "Unknown error in KWS pipeline", "KWS_INTERNAL_ERROR"},
                             std::move(inputEntry), std::max(1, chunkSize)),
      wrapper_(std::move(wrapper)),
      streamId_(streamId),
      outputEntry_(std::move(outputEntry)) {
  outputs_ = SoLiveOutputs(StartCodesId::Kws)
                 .add(SoInputKind::Text, outputEntry_ ? outputEntry_->bufferId : std::string());
  pipelineId = std::string("kws_") +
      std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count());
  cursorId_ = inputCursorId;
}

KwsStreamingPipelineWorker::~KwsStreamingPipelineWorker() {
  // The start hands us its stream even if our thread never launches.
  if (wrapper_) sherpaonnx::SoReleaseNoThrow([this] { releaseEngine(); });
}

void KwsStreamingPipelineWorker::started() {
  NSLog(@"[SherpaOnnx:kws] worker start pipelineId=%@ chunkSize=%d",
        NsUtf8(pipelineId),
        chunkSize_);
}

void KwsStreamingPipelineWorker::prepare() {
  if (!wrapper_) throw std::runtime_error("KWS wrapper is null");
  sampleRate_ = wrapper_->getSampleRate();
}

void KwsStreamingPipelineWorker::processChunk(const std::vector<float> &chunk) {
  wrapper_->acceptWaveform(streamId_, sampleRate_, chunk.data(), chunk.size());
  count(0, chunk.size(), 0);
  // One getResult per decode, with commit and reset on hit.
  flushEngine(false);
  count(1, 0, 0);
}

void KwsStreamingPipelineWorker::resetEngine() {
  wrapper_->resetStream(streamId_);
}

void KwsStreamingPipelineWorker::releaseEngine() {
  if (wrapper_) {
    wrapper_->releaseStream(streamId_);
    wrapper_.reset();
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
  count(0, 0, keyword.size());
  NSLog(@"[SherpaOnnx:kws] hit pipelineId=%@ keyword=%@",
        NsUtf8(pipelineId),
        NsUtf8(keyword));
  wrapper_->resetStream(streamId_);
}

void KwsStreamingPipelineWorker::flushEngine(bool endOfAudio) {
  if (endOfAudio && wrapper_) {
    // Match sherpa-onnx python KWS examples: trailing silence before inputFinished.
    const int sampleRate = wrapper_->getSampleRate();
    const int padSamples =
        std::max(1, static_cast<int>(sampleRate * 0.66f));
    std::vector<float> tail(static_cast<size_t>(padSamples), 0.f);
    wrapper_->acceptWaveform(
        streamId_, sampleRate, tail.data(), tail.size());
    count(0, padSamples, 0);
    NSLog(@"[SherpaOnnx:kws] tailPad pipelineId=%@ samples=%d sr=%d",
          NsUtf8(pipelineId),
          padSamples,
          sampleRate);
    wrapper_->inputFinished(streamId_);
  }
  while (eventsAllowed() && wrapper_->isReady(streamId_)) {
    wrapper_->decode(streamId_);
    maybeCommitHit(wrapper_->getResult(streamId_));
  }
}
