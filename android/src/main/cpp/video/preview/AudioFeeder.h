#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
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

  /**
   * E5: the sound of a composition is cut or padded with silence to the length
   * of the picture (`durationUs` on the output timeline), as the export does,
   * so the sound ends with the picture and the audio clock runs to the end.
   */
  void SetDurationUs(int64_t durationUs) { durationUs_ = durationUs; }
  int64_t durationUs() const { return durationUs_; }
  /** Everything up to the length was written (the feed is done until a restart). */
  bool fedToEnd() const { return packetsEos_; }

  void Start(int64_t tUs, uint64_t gen) {
    gen_ = gen;
    targetUs_ = tUs;
    pendingFrames_ = 0;
    pendingOffset_ = 0;
    padFrame_ = provider_ ? (tUs * std::max(ring_.sampleRate(), 1)) / 1000000LL : -1;
    packetsEos_ = false;
    eosNotified_ = false;
    evictedSkips_ = 0;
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
      int n = provider_->Render(scratch_, 512, &pts);
      if (durationUs_ > 0) n = FitToDuration(n, &pts);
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
        // Dropped by the live ring before it was read: not the end of the
        // sound; it goes on with the oldest packet the buffer still holds (the
        // picture's eviction moves the playhead).
        if (pkt.status.errorCode == kErrFrameEvicted && reader_.SkipEvicted()) {
          ++evictedSkips_;
          continue;
        }
        // The run before is not played out yet: the next wrap waits for it.
        if (wrapOutstanding_ && renderer_ && renderer_->SupportsContinuousLoop() && wantsLoop &&
            wantsLoop()) {
          break;
        }
        EncodedPacket eos;
        decoder_.Submit(eos);
        Drain(true);
        if (WrapForLoop()) continue;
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

  /**
   * Looping with a continuous output: asked when the track has been fed to its end;
   * true wraps the feed to the start of the track instead of ending it.
   */
  std::function<bool()> wantsLoop;
  /** Whether the run that ends at `frame` is as long as the picture (else the end is the plain one). */
  std::function<bool(int64_t frame)> acceptsWrap;
  /**
   * The feed wrapped: `frame` is the index (in the frames written to the output since
   * its flush) of the first frame of the sound's next run.
   */
  std::function<void(uint64_t gen, int64_t frame)> onWrap;
  /** A seek the output's sound runs through (the loop restart) only moves the generation. */
  void SetGeneration(uint64_t gen) { gen_ = gen; }
  /** The output played up to the wrap: the next run's end may wrap again. */
  void WrapConsumed() { wrapOutstanding_ = false; }

  void Flush(uint64_t gen) {
    gen_ = gen;
    decoder_.Flush();
    ring_.Clear();
    pendingFrames_ = 0;
    pendingOffset_ = 0;
    packetsEos_ = false;
    eosNotified_ = false;
    wrapOutstanding_ = false;
    evictedSkips_ = 0;
    if (renderer_) renderer_->Flush(gen);
  }

  PcmRing& ring() { return ring_; }
  /** Packets the live ring dropped before they were read (skipped). */
  int64_t evictedSkips() const { return evictedSkips_; }

 private:
  /**
   * Cuts `n` rendered frames at `durationUs_` and, when the provider ended
   * before it, makes silence up to it. Frames are counted, never summed in
   * microseconds.
   */
  int FitToDuration(int n, int64_t* ptsUs) {
    const int rate = std::max(ring_.sampleRate(), 1);
    const int ch = std::max(ring_.channels(), 1);
    const int64_t limit = (durationUs_ * rate) / 1000000LL;
    int64_t frame = padFrame_;
    if (n > 0) {
      // The provider's time is its frame divided into microseconds: back to the
      // nearest frame (truncating lands one frame early on most blocks).
      frame = (*ptsUs * rate + 500000LL) / 1000000LL;
      padFrame_ = frame + n;
    } else {
      if (padFrame_ < 0) return 0;
      frame = padFrame_;
      n = 512;
      std::memset(scratch_, 0, sizeof(float) * static_cast<size_t>(n) * ch);
      *ptsUs = (frame * 1000000LL) / rate;
      padFrame_ = frame + n;
    }
    if (frame >= limit) return 0;
    return static_cast<int>(std::min<int64_t>(n, limit - frame));
  }

  bool WrapForLoop() {
    if (provider_ || !renderer_ || !renderer_->SupportsContinuousLoop() || !wantsLoop ||
        !wantsLoop()) {
      return false;
    }
    // Everything the output will have been given when this run's last frame is in.
    const int64_t frame = renderer_->FramesWritten() + (pendingFrames_ - pendingOffset_) +
                          ring_.availableRead();
    if (acceptsWrap && !acceptsWrap(frame)) return false;
    if (!reader_.SeekTo(0).ok) return false;
    decoder_.Flush();
    if (!decoder_.Configure(*reader_.track(), 2).ok) return false;
    targetUs_ = 0;
    lastPtsUs_ = 0;
    wrapOutstanding_ = true;
    if (onWrap) onWrap(gen_, frame);
    return true;
  }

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
  std::shared_ptr<IPcmProvider> provider_;
  float scratch_[1024]{};
  uint64_t gen_ = 0;
  int64_t targetUs_ = 0;
  int64_t lastPtsUs_ = 0;
  float pending_[2048]{};
  int pendingFrames_ = 0;
  int pendingOffset_ = 0;
  int64_t pendingPtsUs_ = 0;
  int64_t durationUs_ = 0;
  /** Frame after the last the provider rendered (-1 before the first). */
  int64_t padFrame_ = -1;
  int64_t pendingBaseUs_ = 0;
  bool packetsEos_ = false;
  bool eosNotified_ = false;
  bool wrapOutstanding_ = false;
  int64_t evictedSkips_ = 0;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
