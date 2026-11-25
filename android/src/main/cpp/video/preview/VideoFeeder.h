#pragma once

#include <cstdint>
#include <memory>
#include <optional>

#include "VideoEntry.h"
#include "VideoLog.h"
#include "VideoPacketReader.h"
#include "preview/Renderers.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

class VideoFeeder {
 public:
  VideoFeeder(std::shared_ptr<VideoEntry> entry, IVideoRenderer* renderer)
      : entry_(entry), reader_(std::move(entry)), renderer_(renderer) {}

  void Start(int64_t tUs, SeekMode mode, uint64_t gen) {
    gen_ = gen;
    eos_ = false;
    pending_.reset();
    targetUs_ = tUs;
    preroll_ = false;
    const Timeline* tl = entry_ ? entry_->timeline() : nullptr;
    if (mode == SeekMode::Accurate && tl != nullptr && tl->frameCount() > 0) {
      // The frame an exact seek shows is the one nearest to the target (the
      // same midpoint rule as an exported frame), not the first one that
      // starts after it. Decoding starts at the keyframe at or before it.
      int64_t idx = tl->FirstSampleAtOrAfterMid(tUs);
      if (idx >= tl->frameCount()) idx = tl->frameCount() - 1;
      SampleEntry s;
      if (tl->Get(idx, &s).ok) {
        targetUs_ = s.ptsUs;
        preroll_ = true;
        (void)reader_.SeekToKeyframeAtOrBefore(idx);
        return;
      }
    }
    (void)reader_.SeekToKeyframe(tUs);
  }

  /** Presentation time of the first frame an exact seek shows. */
  int64_t targetUs() const { return targetUs_; }

  /**
   * Offers packets until the renderer stops taking them (its decoder has no
   * free input) or the burst is used up. A decoder behind a B-frame stream
   * emits its first frame only after several packets, so one packet per pump
   * would make the preview wait for it.
   */
  void Pump() {
    constexpr int kBurst = 8;
    for (int n = 0; n < kBurst; ++n) {
      if (!PumpOne()) return;
    }
  }

  void Flush(uint64_t gen) {
    gen_ = gen;
    eos_ = false;
    pending_.reset();
    if (renderer_) renderer_->Flush(gen);
  }

 private:
  /** One packet to the renderer; false when feeding should stop for now. */
  bool PumpOne() {
    if (!renderer_ || eos_) return false;
    if (!renderer_->ReadyForMore()) {
      return false;
    }
    if (!pending_) {
      auto pkt = reader_.Next(0);
      if (!pkt.ok()) {
        // The tail of a live buffer that still records: more comes later.
        if (pkt.status.errorCode == kErrTryAgain) return false;
        renderer_->SignalEos(gen_);
        eos_ = true;
        return false;
      }
      pending_ = std::move(pkt.value);
    }
    const EncodedPacket& pkt = *pending_;
    // By presentation time, not by position in the stream: a B-frame fed after
    // the first frame at the target is still before it.
    const bool display = !preroll_ || pkt.ptsUs >= targetUs_;
    auto st = renderer_->Submit(pkt, display, gen_);
    if (!st.ok) {
      if (st.errorCode == kErrTryAgain) {
        return false;
      }
      VIDEO_LOGW("video.preview.feed submit_fail ptsUs=%lld gen=%llu code=%s msg=%s",
                 static_cast<long long>(pkt.ptsUs),
                 static_cast<unsigned long long>(gen_), st.errorCode.c_str(),
                 st.errorMessage.c_str());
      pending_.reset();
      return false;
    }
    pending_.reset();
    return true;
  }

  std::shared_ptr<VideoEntry> entry_;
  VideoPacketReader reader_;
  IVideoRenderer* renderer_ = nullptr;
  uint64_t gen_ = 0;
  int64_t targetUs_ = 0;
  bool preroll_ = false;
  bool eos_ = false;
  std::optional<EncodedPacket> pending_;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
