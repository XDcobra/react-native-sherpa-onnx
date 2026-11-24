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

/**
 * Sound for a preview that does not come from the clip's track (a mixer): PCM
 * on the preview's media timeline, rendered on the pump thread.
 */
class IPcmProvider {
 public:
  virtual ~IPcmProvider() = default;
  virtual int sampleRate() const = 0;
  virtual int channels() const = 0;
  /** The next `Render` starts at media time `tUs`. */
  virtual void Seek(int64_t tUs) = 0;
  /**
   * Up to `frames` interleaved frames from the playhead; `*ptsUs` is the media
   * time of the first. 0 at the end of the sound.
   */
  virtual int Render(float* out, int frames, int64_t* ptsUs) = 0;
};

class AudioFeeder {
 public:
  AudioFeeder(std::shared_ptr<VideoEntry> entry, IAudioRenderer* renderer,
              std::shared_ptr<IPcmProvider> provider = nullptr)
      : reader_(std::move(entry)), renderer_(renderer), provider_(std::move(provider)) {}

  Status Configure(const AudioTrackInfo& info) {
    if (provider_) {
      ring_.Configure(provider_->sampleRate(), std::min(provider_->channels(), 2));
      if (renderer_) return renderer_->Open(ring_.sampleRate(), ring_.channels());
      return Status::Ok();
    }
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
    if (provider_) {
      provider_->Seek(tUs);
      ring_.Clear();
      return;
    }
    (void)reader_.SeekTo(tUs);
    decoder_.Flush();
    (void)decoder_.Configure(*reader_.track(), 2);
    ring_.Clear();
  }

  /** Called once per Start/Flush when the track has been fed to its end; carries the generation of that start. */
  std::function<void(uint64_t gen)> onEos;

  void Pump() {
    if (!renderer_) return;
    while (provider_ && !packetsEos_ && ring_.availableWrite() > 1024) {
      int64_t pts = 0;
      const int n = provider_->Render(scratch_, 512, &pts);
      if (n <= 0) {
        packetsEos_ = true;
        break;
      }
      ring_.Write(scratch_, n, pts);
    }
    while (!provider_ && ring_.availableWrite() > 1024) {
      if (packetsEos_) break;
      auto pkt = reader_.Next(0);
      if (!pkt.ok()) {
        if (pkt.status.errorCode == kErrTryAgain) break;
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
    }
    if (pendingFrames_ > 0 && renderer_) {
      const int ch = std::max(ring_.channels(), 1);
      const int remain = pendingFrames_ - pendingOffset_;
      const int w = renderer_->Write(pending_ + pendingOffset_ * ch, remain,
                                     pendingPtsUs_);
      if (w > 0) {
        pendingPtsUs_ += (static_cast<int64_t>(w) * 1000000LL) /
                         std::max(ring_.sampleRate(), 1);
        pendingOffset_ += w;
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
    if (renderer_) renderer_->Flush(gen);
  }

  PcmRing& ring() { return ring_; }

 private:
  void Drain(bool) {
    PcmChunk chunk;
    while (decoder_.Receive(&chunk)) {
      int begin = 0;
      if (chunk.ptsUs < targetUs_ && chunk.sampleRate > 0) {
        const int64_t skip = ((targetUs_ - chunk.ptsUs) * chunk.sampleRate) /
                             1000000;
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
  std::shared_ptr<IPcmProvider> provider_;
  float scratch_[1024]{};
  uint64_t gen_ = 0;
  int64_t targetUs_ = 0;
  int64_t lastPtsUs_ = 0;
  float pending_[2048]{};
  int pendingFrames_ = 0;
  int pendingOffset_ = 0;
  int64_t pendingPtsUs_ = 0;
  bool packetsEos_ = false;
  bool eosNotified_ = false;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
