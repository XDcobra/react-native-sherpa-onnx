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
    atTail_ = false;
    evicted_ = false;
    submitFailed_ = false;
    pending_.reset();
    targetUs_ = tUs;
    requestedUs_ = tUs;
    mode_ = mode;
    preroll_ = false;
    // A recording live buffer without a frame yet: placed once the first
    // ones arrive (a keyframe lookup in an empty timeline finds nothing, and
    // the feeder waited at no index for good).
    placed_ = Place();
  }

  /** Presentation time of the first frame an exact seek shows. */
  int64_t targetUs() const { return targetUs_; }

  /** Fed up to the newest packet of a recording live buffer (waiting for more). */
  bool atTail() const { return atTail_; }
  /** The next packet was dropped by the live ring before it could be fed. */
  bool evicted() const { return evicted_; }
  /** The feed reached the end of the stream (the renderer was told). */
  bool eos() const { return eos_; }
  /** The renderer refused a packet since the start (it cannot show this run). */
  bool submitFailed() const { return submitFailed_; }

  /**
   * Offers packets until the renderer stops taking them (its decoder has no
   * free input) or the burst is used up. A decoder behind a B-frame stream
   * emits its first frame only after several packets, so one packet per pump
   * would make the preview wait for it.
   */
  /** Returns how many packets went to the renderer (up to the burst of 8). */
  static constexpr int kBurst = 8;
  int Pump() {
    for (int n = 0; n < kBurst; ++n) {
      if (!PumpOne()) return n;
    }
    return kBurst;
  }

  void Flush(uint64_t gen) {
    gen_ = gen;
    eos_ = false;
    atTail_ = false;
    evicted_ = false;
    pending_.reset();
    if (renderer_) renderer_->Flush(gen);
  }

 private:
  /** Puts the reader where the start asked for; false while there is no frame. */
  bool Place() {
    const Timeline* tl = entry_ ? entry_->timeline() : nullptr;
    if (tl != nullptr && tl->frameCount() == 0 &&
        entry_->state() == VideoBufferState::Recording) {
      return false;
    }
    if (mode_ == SeekMode::Accurate && tl != nullptr && tl->frameCount() > 0) {
      // The frame an exact seek shows is the one nearest to the target (the
      // same midpoint rule as an exported frame), not the first one that
      // starts after it. Decoding starts at the keyframe at or before it.
      // Frame and keyframe from one look: in a live buffer that records, a
      // late B-frame moves the frames after it one index up.
      Timeline::Located at;
      if (tl->Locate(requestedUs_, Timeline::Pick::Nearest, &at)) {
        targetUs_ = at.ptsUs;
        preroll_ = true;
        // Also when a recording live buffer places the seek late: the
        // renderer learns the frame before its first packet.
        if (renderer_) renderer_->ExpectFirstFrame(targetUs_);
        (void)reader_.SeekToKeyframeOf(at);
        return true;
      }
    }
    (void)reader_.SeekToKeyframe(requestedUs_);
    return true;
  }

  /** One packet to the renderer; false when feeding should stop for now. */
  bool PumpOne() {
    if (!renderer_ || eos_ || evicted_) return false;
    if (!placed_ && !(placed_ = Place())) {
      atTail_ = true;
      return false;
    }
    if (!renderer_->ReadyForMore()) {
      return false;
    }
    if (!pending_) {
      auto pkt = reader_.Next(0);
      if (!pkt.ok()) {
        // The tail of a live buffer that still records: more comes later.
        if (pkt.status.errorCode == kErrTryAgain) {
          atTail_ = true;
          return false;
        }
        // A live ring dropped the next packet before it was fed: not the end;
        // the player moves the playhead to what the buffer still holds.
        if (pkt.status.errorCode == kErrFrameEvicted) {
          evicted_ = true;
          return false;
        }
        renderer_->SignalEos(gen_);
        eos_ = true;
        return false;
      }
      pending_ = std::move(pkt.value);
      atTail_ = false;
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
      submitFailed_ = true;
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
  int64_t requestedUs_ = 0;
  SeekMode mode_ = SeekMode::Accurate;
  bool placed_ = false;
  bool preroll_ = false;
  bool eos_ = false;
  bool atTail_ = false;
  bool evicted_ = false;
  bool submitFailed_ = false;
  std::optional<EncodedPacket> pending_;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
