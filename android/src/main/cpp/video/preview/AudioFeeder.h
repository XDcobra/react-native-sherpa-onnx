#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>

#include "audio/AudioPacketReader.h"
#include "audio/FfmpegAudioDecoder.h"
#include "preview/PcmRing.h"
#include "preview/Renderers.h"
#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

class AudioFeeder {
 public:
  AudioFeeder(std::shared_ptr<VideoEntry> entry, IAudioRenderer* renderer)
      : reader_(std::move(entry)), renderer_(renderer) {}

  Status Configure(const AudioTrackInfo& info) {
    auto st = decoder_.Configure(info, 2);
    if (!st.ok) return st;
    ring_.Configure(info.sampleRate, std::min(info.channels, 2));
    if (renderer_) return renderer_->Open(ring_.sampleRate(), ring_.channels());
    return Status::Ok();
  }

  void Start(int64_t tUs, uint64_t gen) {
    gen_ = gen;
    targetUs_ = tUs;
    pendingFrames_ = 0;
    pendingOffset_ = 0;
    packetsEos_ = false;
    eosNotified_ = false;
    evictedSkips_ = 0;
    (void)reader_.SeekTo(tUs);
    decoder_.Flush();
    (void)decoder_.Configure(*reader_.track(), 2);
    ring_.Clear();
  }

  /** Called once per Start/Flush when the track has been fed to its end; carries the generation of that start. */
  std::function<void(uint64_t gen)> onEos;

  void Pump() {
    if (!renderer_) return;
    while (ring_.availableWrite() > 1024) {
      if (packetsEos_) break;
      auto pkt = reader_.Next(0);
      if (!pkt.ok()) {
        if (pkt.status.errorCode == kErrTryAgain) break;
        // Dropped by the live ring before it was read: not the end of the
        // sound; it goes on with the oldest packet the buffer still holds (the
        // picture's eviction moves the playhead).
        if (pkt.status.errorCode == kErrFrameEvicted && reader_.SkipEvicted()) {
          ++evictedSkips_;
          continue;
        }
        EncodedPacket eos;
        decoder_.Submit(eos);
        Drain(true);
        packetsEos_ = true;
        break;
      }
      if (pkt.value.ptsUs + 30000 < targetUs_ && lastPtsUs_ > 0 &&
          pkt.value.ptsUs > lastPtsUs_ + 30000) {
        // gap: pad silence in the ring
      }
      decoder_.Submit(pkt.value);
      Drain(false);
      lastPtsUs_ = pkt.value.ptsUs;
    }
    if (pendingFrames_ == 0) {
      pendingOffset_ = 0;
      pendingFrames_ = ring_.Read(pending_, 512, &pendingPtsUs_);
      pendingBaseUs_ = pendingPtsUs_;
    }
    if (pendingFrames_ > 0 && renderer_) {
      const int ch = std::max(ring_.channels(), 1);
      const int remain = pendingFrames_ - pendingOffset_;
      const int w = renderer_->Write(pending_ + pendingOffset_ * ch, remain,
                                     pendingPtsUs_);
      if (w > 0) {
        pendingOffset_ += w;
        // From the block's own time and the frames written of it, divided once
        // (adding the truncated time of each partial write drifts).
        pendingPtsUs_ = pendingBaseUs_ + (static_cast<int64_t>(pendingOffset_) * 1000000LL) /
                                             std::max(ring_.sampleRate(), 1);
        if (pendingOffset_ >= pendingFrames_) {
          pendingFrames_ = 0;
          pendingOffset_ = 0;
        }
      }
    }
    if (packetsEos_ && !eosNotified_ && pendingFrames_ == 0 &&
        ring_.availableRead() == 0 && onEos) {
      eosNotified_ = true;
      onEos(gen_);
    }
  }

  void Flush(uint64_t gen) {
    gen_ = gen;
    decoder_.Flush();
    ring_.Clear();
    pendingFrames_ = 0;
    pendingOffset_ = 0;
    packetsEos_ = false;
    eosNotified_ = false;
    evictedSkips_ = 0;
    if (renderer_) renderer_->Flush(gen);
  }

  PcmRing& ring() { return ring_; }
  /** Packets the live ring dropped before they were read (skipped). */
  int64_t evictedSkips() const { return evictedSkips_; }

 private:
  void Drain(bool) {
    PcmChunk chunk;
    while (decoder_.Receive(&chunk)) {
      int begin = 0;
      if (chunk.ptsUs < targetUs_ && chunk.sampleRate > 0) {
        // Rounded, like the frame index of a time elsewhere: truncating kept the
        // last frame of the AAC priming (-21333 us is 1023.98 frames, not 1023)
        // as the first sample of a preview that starts at 0.
        const int64_t skip =
            ((targetUs_ - chunk.ptsUs) * chunk.sampleRate + 500000) / 1000000;
        begin = static_cast<int>(
            std::min<int64_t>(std::max<int64_t>(skip, 0), chunk.frames));
      }
      const int keep = chunk.frames - begin;
      if (keep > 0) {
        ring_.Write(chunk.data + begin * chunk.channels, keep,
                    chunk.ptsUs +
                        (static_cast<int64_t>(begin) * 1000000) /
                            std::max(chunk.sampleRate, 1));
      }
      decoder_.ReturnChunk(&chunk);
    }
  }

  AudioPacketReader reader_;
  FfmpegAudioDecoder decoder_;
  PcmRing ring_;
  IAudioRenderer* renderer_ = nullptr;
  uint64_t gen_ = 0;
  int64_t targetUs_ = 0;
  int64_t lastPtsUs_ = 0;
  float pending_[2048]{};
  int pendingFrames_ = 0;
  int pendingOffset_ = 0;
  int64_t pendingPtsUs_ = 0;
  int64_t pendingBaseUs_ = 0;
  bool packetsEos_ = false;
  bool eosNotified_ = false;
  int64_t evictedSkips_ = 0;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
