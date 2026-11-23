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
      : reader_(std::move(entry)), renderer_(renderer) {}

  void Start(int64_t tUs, SeekMode mode, uint64_t gen) {
    gen_ = gen;
    eos_ = false;
    pending_.reset();
    (void)reader_.SeekToKeyframe(tUs);
    targetUs_ = tUs;
    preroll_ = mode == SeekMode::Accurate;
  }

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
        renderer_->SignalEos(gen_);
        eos_ = true;
        return false;
      }
      pending_ = std::move(pkt.value);
    }
    const EncodedPacket& pkt = *pending_;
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
    if (display) preroll_ = false;
    pending_.reset();
    return true;
  }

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
