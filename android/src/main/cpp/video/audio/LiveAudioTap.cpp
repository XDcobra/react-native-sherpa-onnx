#include "audio/LiveAudioTap.h"

#include "VideoEntry.h"
#include "VideoLog.h"
#include "VideoRegistry.h"
#include "audio/AudioPacketReader.h"
#include "audio/FfmpegAudioDecoder.h"
#include "live/LiveVideoEntry.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace sherpa_onnx {
namespace video {

namespace {

// A jump of the media time above this is a gap the tap reports.
constexpr int64_t kGapToleranceUs = 1000;

}  // namespace

Status LiveAudioTap::Start(std::shared_ptr<VideoEntry> entry, int targetRate,
                           SamplesFn fn, int64_t* mediaStartUs) {
  Stop();
  if (!entry || !entry->audioTrack() || !entry->audioTrack()->decodable) {
    return Status::Fail(kErrNoAudioTrack, "live tap");
  }
  entry_ = std::move(entry);
  fn_ = std::move(fn);
  targetRate_ = targetRate > 0 ? targetRate : 0;
  decodeTrack_ = *entry_->audioTrack();

  // Pin the first packet now, so the start reported here is where the PCM
  // starts even when the buffer drops that packet before the thread runs.
  const AudioTimeline* tl = entry_->audioTimeline();
  const int64_t count = tl != nullptr ? tl->size() : 0;
  haveFirst_ = false;
  startIndex_ = count;
  for (int64_t i = 0; i < count; ++i) {
    if (entry_->ReadAudioPacket(i, &first_).ok) {
      startIndex_ = i;
      haveFirst_ = true;
      break;
    }
  }
  // The decoder drops the encoder priming only at the stream's first packet.
  const int64_t streamStartUs = decodeTrack_.startUs;
  if (haveFirst_) {
    const bool streamStart = streamStartUs != INT64_MIN
                                 ? first_.ptsUs <= streamStartUs
                                 : startIndex_ == 0;
    if (streamStart) {
      mediaStartUs_ = FirstRealAudioSampleUs(decodeTrack_, first_.ptsUs);
    } else {
      // The buffer dropped the stream's first packet. A kept packet can still
      // hold priming (an encoder whose priming spans more than one packet,
      // Apple's AAC: 2112 samples): the PCM starts at the first real sample, as
      // HeldAudioStartUs says, and the decoder drops what is left of the priming.
      // The stream's first packet is the timeline's start, held or not (a producer
      // that feeds packets leaves the track's own start time unset).
      const int64_t firstRealUs = FirstRealAudioSampleUs(decodeTrack_, tl->startUs());
      const int rate = decodeTrack_.sampleRate;
      int64_t leftover = 0;
      if (firstRealUs > first_.ptsUs && rate > 0) {
        leftover = static_cast<int64_t>(std::llround(static_cast<double>(firstRealUs) * rate / 1e6)) -
                   static_cast<int64_t>(std::llround(static_cast<double>(first_.ptsUs) * rate / 1e6));
      }
      decodeTrack_.initialPaddingSamples = static_cast<int32_t>(std::max<int64_t>(leftover, 0));
      // The decoder cancels the priming of a decode that starts after the
      // stream's start (`startUs`); this one starts inside it.
      decodeTrack_.startUs = INT64_MIN;
      mediaStartUs_ = std::max(first_.ptsUs, firstRealUs);
    }
  } else if (count == 0) {
    // No audio yet: the PCM starts with the stream's first packet.
    mediaStartUs_ = FirstRealAudioSampleUs(
        decodeTrack_, streamStartUs != INT64_MIN ? streamStartUs : 0);
  } else {
    // All audio so far was dropped: the next packet comes after the last one.
    decodeTrack_.initialPaddingSamples = 0;
    mediaStartUs_ = tl->endUs();
  }
  if (mediaStartUs) *mediaStartUs = mediaStartUs_;

  delivered_ = 0;
  needAnchor_ = true;
  expectedNextUs_ = mediaStartUs_;
  run_.store(true);
  th_ = std::thread([this] { Loop(); });
  return Status::Ok();
}

void LiveAudioTap::Stop() {
  run_.store(false);
  if (th_.joinable()) th_.join();
}

void LiveAudioTap::Loop() {
  AudioPacketReader reader(entry_);
  FfmpegAudioDecoder decoder;
  auto st = decoder.Configure(decodeTrack_, 1);
  if (!st.ok) {
    VIDEO_LOGE("video.audio tap configure %s", st.errorMessage.c_str());
    return;
  }
  auto drain = [&] {
    PcmChunk chunk;
    while (decoder.Receive(&chunk)) {
      if (chunk.frames > 0) Deliver(chunk);
      decoder.ReturnChunk(&chunk);
    }
  };
  if (haveFirst_) {
    decoder.Submit(first_);
    drain();
    reader.SetNextIndex(startIndex_ + 1);
  } else {
    reader.SetNextIndex(startIndex_);
  }
  while (run_.load()) {
    auto pkt = reader.Next(50);
    if (!pkt.ok()) {
      // The live buffer no longer holds this packet (a ring-only or capped
      // buffer dropped it): go on from the oldest one it still holds. The
      // decoder starts over there; the next chunk reports the gap.
      if (pkt.status.errorCode == kErrFrameEvicted && reader.SkipEvicted()) {
        decoder.Flush();
        needAnchor_ = true;
        continue;
      }
      auto live = std::dynamic_pointer_cast<LiveVideoEntry>(entry_);
      if (!live || live->state() != VideoBufferState::Recording) break;
      continue;
    }
    decoder.Submit(pkt.value);
    drain();
  }
}

void LiveAudioTap::Deliver(const PcmChunk& chunk) {
  const int srcRate = chunk.sampleRate > 0 ? chunk.sampleRate : decodeTrack_.sampleRate;
  if (srcRate <= 0) return;
  if (needAnchor_) {
    const int64_t jump = chunk.ptsUs - expectedNextUs_;
    if (jump > kGapToleranceUs || jump < -kGapToleranceUs) {
      EmitGap(chunk.ptsUs, jump);
    }
    needAnchor_ = false;
    anchorUs_ = chunk.ptsUs;
    anchorRate_ = srcRate;
    inFrames_ = 0;
    outFrames_ = 0;
  }
  mono_.resize(static_cast<size_t>(chunk.frames));
  const int ch = std::max(chunk.channels, 1);
  for (int i = 0; i < chunk.frames; ++i) {
    float s = 0;
    for (int c = 0; c < ch; ++c) s += chunk.data[i * ch + c];
    mono_[static_cast<size_t>(i)] = s / static_cast<float>(ch);
  }
  const int outRate = targetRate_ > 0 ? targetRate_ : srcRate;
  const int64_t inEnd = inFrames_ + chunk.frames;
  if (outRate == srcRate) {
    if (fn_) fn_(mono_.data(), chunk.frames, outRate);
    delivered_ += chunk.frames;
    outFrames_ += chunk.frames;
  } else {
    // Output frame k of the stretch is source frame floor(k * src / out).
    // The phase runs on across chunks: no fraction is lost per chunk.
    const int64_t outEnd =
        (inEnd * outRate + srcRate - 1) / srcRate;  // first k with k*src/out >= inEnd
    const int64_t n = outEnd - outFrames_;
    if (n > 0) {
      out_.resize(static_cast<size_t>(n));
      for (int64_t k = 0; k < n; ++k) {
        int64_t src = (outFrames_ + k) * srcRate / outRate - inFrames_;
        src = std::min<int64_t>(std::max<int64_t>(src, 0), chunk.frames - 1);
        out_[static_cast<size_t>(k)] = mono_[static_cast<size_t>(src)];
      }
      if (fn_) fn_(out_.data(), static_cast<int>(n), outRate);
      delivered_ += n;
      outFrames_ = outEnd;
    }
  }
  inFrames_ = inEnd;
  expectedNextUs_ = anchorUs_ + inFrames_ * 1000000LL / anchorRate_;
}

void LiveAudioTap::EmitGap(int64_t atUs, int64_t skippedUs) {
  char json[160];
  std::snprintf(json, sizeof(json),
                "{\"sampleIndex\":%lld,\"mediaTimeUs\":%lld,\"skippedUs\":%lld}",
                static_cast<long long>(delivered_), static_cast<long long>(atUs),
                static_cast<long long>(skippedUs));
  VIDEO_LOGI("video.audio tap gap %s", json);
  VideoRegistry::Instance().Emit("audioTapGap", entry_->id(), json);
}

}  // namespace video
}  // namespace sherpa_onnx
