#include "SttPipelineWorker.h"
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
  : SoAudioStreamingWorker({"STT_OUT_OF_MEMORY", "STT_TRANSCRIBE_FAILED",
                            "Unknown error in STT pipeline", "STT_INTERNAL_ERROR"},
                           std::move(inputEntry), std::max(1, chunkSize)),
    engine_(std::move(engine)),
    wrapper_(engine_.get()),
    streamId_(streamId),
    outputEntry_(std::move(outputEntry))
{
  outputs_ = SoLiveOutputs(StartCodesId::Stt)
                 .add(SoInputKind::Text, outputEntry_ ? outputEntry_->bufferId : std::string());
  pipelineId = std::string("stt_") +
    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  cursorId_ = inputCursorId;
}

void SttPipelineWorker::prepare() {
  if (!wrapper_) throw std::runtime_error("STT wrapper is null");
  sampleRate_ = wrapper_->getSampleRate();
}

void SttPipelineWorker::processChunk(const std::vector<float> &chunk) {
  wrapper_->acceptWaveform(streamId_, sampleRate_, chunk.data(), chunk.size());
  count(0, chunk.size(), 0);

  while (wrapper_->isReady(streamId_)) {
    wrapper_->decode(streamId_);
  }

  count(1, 0, 0);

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

  if (eventsAllowed() && wrapper_->isEndpoint(streamId_)) {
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
      count(0, 0, result.text.size());
      if (eventsAllowed() && !txt_live_write_partial(outputEntry_, "", &err)) {
        throw SoOutputWriteError("Failed to clear partial text: " + err);
      }
    }
    wrapper_->resetStream(streamId_);
  }
}

void SttPipelineWorker::resetEngine() {
  wrapper_->resetStream(streamId_);
  std::string err;
  if (!txt_live_write_partial(outputEntry_, "", &err)) {
    throw SoOutputWriteError("Failed to clear partial text during reset: " + err);
  }
}

void SttPipelineWorker::releaseEngine() {
  if (wrapper_) wrapper_->releaseStream(streamId_);
  wrapper_ = nullptr;
  engine_.reset();
}

void SttPipelineWorker::flushEngine(bool endOfAudio) {
  // At end of audio, zeros go in first: InputFinished does not pad, so a short input would
  // never fill one encoder chunk and a longer one would lose its last partial chunk. The
  // padding is not counted in unitsRead. A mid-stream flush is never padded.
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
    const auto status = getStatus();
    sherpaonnx::ClampTimestampsToInputEnd(result.timestampsUs, status.unitsRead,
                                          wrapper_->getSampleRate(), result.startTimeUs);
    const std::string &ft = dbgFirstHypothesis_;
    const std::string &rt = result.text;
    const std::string ftTrim = TrimCopy(ft);
    const std::string rtTrim = TrimCopy(rt);
    const bool finalExtendsFirstOpening =
      !ftTrim.empty() && rtTrim.size() >= ftTrim.size() &&
      rtTrim.compare(0, ftTrim.size(), ftTrim) == 0;
    NSLog(
      @"[SherpaOnnx:SttPipelineWorker] sessionEnd {pipelineId=%@, unitsRead=%lld, chunks=%lld, endpointCommits=%d, tailPadSamples=%zu, tailDecodePasses=%d, firstHypLen=%zu, finalLen=%zu, finalExtendsFirst=%d, preview=%@}",
      NsUtf8(pipelineId),
      (long long)status.unitsRead,
      (long long)status.chunksProcessed,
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

    count(0, 0, result.text.size());

    if (eventsAllowed() && !txt_live_write_partial(outputEntry_, "", &err)) {
      throw SoOutputWriteError("Failed to clear partial text after flush: " + err);
    }
  }
}
