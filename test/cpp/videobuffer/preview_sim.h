// Fake time for the preview host tests: a clock moved by hand, a sound output
// that plays on it, a producer that delivers a clip's packets on it as a
// realtime ingest does, and the pump stepped by hand. A run then gives the
// same result however busy the machine is.
#pragma once

#include "demux/FfmpegDemuxer.h"
#include "live/LiveVideoEntry.h"
#include "preview/PlaybackClock.h"
#include "preview/PreviewPlayer.h"
#include "preview/Renderers.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace preview_sim {

using sherpa_onnx::video::EncodedPacket;
using sherpa_onnx::video::FfmpegDemuxer;
using sherpa_onnx::video::LiveVideoEntry;
using sherpa_onnx::video::Status;
using sherpa_onnx::video::preview::IAudioRenderer;
using sherpa_onnx::video::preview::PreviewPlayer;
using sherpa_onnx::video::preview::TimeSource;

/** The time of a test (ns), moved by hand. */
struct SimTime {
  std::atomic<int64_t> ns{1'000'000'000LL};
  TimeSource Source() {
    return [this] { return ns.load(); };
  }
  int64_t Now() const { return ns.load(); }
  void AdvanceUs(int64_t us) { ns.fetch_add(us * 1000); }
};

/**
 * A sound output on SimTime. Started, it plays `speed` times real time (0.75:
 * the emulator's audio under load); it holds at most a quarter second that was
 * not played yet; Flush empties it and resets its position, like AudioTrack.
 *
 * `timestamps`: it reports AudioTrack-style timestamps (frame, time of that
 * frame). `staleTimestampAfterFlush`: like a device whose timestamp survives a
 * flush, it reports the last one from before the flush until it played 300 ms
 * after it.
 */
class SimOut : public IAudioRenderer {
 public:
  explicit SimOut(SimTime* t, double speed = 1.0) : t_(t), speed_(speed) {}

  Status Open(int sampleRate, int) override {
    rate_ = sampleRate;
    return Status::Ok();
  }
  void Start() override {
    Advance();
    playing_ = true;
    ++starts;
  }
  void Pause() override {
    Advance();
    playing_ = false;
  }
  void Flush(uint64_t) override {
    Advance();
    if (staleTimestampAfterFlush && head_ > 0) {
      staleFrame_ = head_;
      staleNs_ = t_->Now();
      haveStale_ = true;
    }
    written_ = head_ = 0;
    playedSinceFlush_ = 0;
    playing_ = false;
  }
  void SetVolume(float) override {}
  int64_t queuedFrames() const override { return written_ - head_; }
  int Write(const float*, int frames, int64_t) override {
    Advance();
    if (rate_ / 4 - (written_ - head_) < frames) return 0;
    written_ += frames;
    return frames;
  }
  void Close() override {}
  bool Timestamp(int64_t* framePosition, int64_t* nanoTime) override {
    if (!timestamps) return false;
    Advance();
    if (haveStale_ && playedSinceFlush_ < rate_ * 3 / 10) {
      *framePosition = staleFrame_;
      *nanoTime = staleNs_;
      return true;
    }
    haveStale_ = false;
    if (!playing_) return false;
    *framePosition = head_;
    *nanoTime = t_->Now();
    return true;
  }
  int64_t HeadPosition() override {
    Advance();
    return head_;
  }
  int64_t FramesWritten() override { return written_; }
  bool PlayedOut() override {
    Advance();
    return head_ >= written_;
  }

  bool timestamps = false;
  bool staleTimestampAfterFlush = false;
  int starts = 0;

 private:
  void Advance() {
    const int64_t now = t_->Now();
    if (lastNs_ != 0 && playing_) {
      carry_ += static_cast<double>(now - lastNs_) * rate_ * speed_ / 1e9;
      const auto f = static_cast<int64_t>(carry_);
      carry_ -= static_cast<double>(f);
      const int64_t before = head_;
      head_ = std::min(written_, head_ + f);
      playedSinceFlush_ += head_ - before;
    }
    lastNs_ = now;
  }

  SimTime* t_;
  double speed_;
  bool playing_ = false;
  int rate_ = 48000;
  int64_t written_ = 0, head_ = 0, lastNs_ = 0;
  double carry_ = 0;
  int64_t playedSinceFlush_ = 0;
  bool haveStale_ = false;
  int64_t staleFrame_ = 0, staleNs_ = 0;
};

/**
 * A view's renderer: it takes every packet and shows the first displayable
 * one of each run at once (the seek's frame is the one the feeder picks).
 * `eosAtClock`: like the platform renderers, the end of the stream is
 * reported when the clock reaches the last frame queued (a display layer, a
 * decoder that still holds frames), not when the feeder signals it.
 */
class SimVideo : public sherpa_onnx::video::preview::IVideoRenderer {
 public:
  Status Configure(const sherpa_onnx::video::VideoTrackInfo&) override { return Status::Ok(); }
  Status Submit(const EncodedPacket& pkt, bool display, uint64_t gen) override {
    if (display && gen != shownGen_) {
      shownGen_ = gen;
      shown.push_back(pkt.ptsUs);
      if (onFirstFrameShown) onFirstFrameShown(gen, pkt.ptsUs);
    }
    lastQueuedUs_ = std::max(lastQueuedUs_, pkt.ptsUs);
    return Status::Ok();
  }
  bool ReadyForMore() const override { return true; }
  void Flush(uint64_t) override {
    eosPending_ = false;
    lastQueuedUs_ = 0;
  }
  void SignalEos(uint64_t gen) override {
    if (!eosAtClock) {
      if (onEos) onEos(gen);
      return;
    }
    eosPending_ = true;
    eosGen_ = gen;
    drainsSinceEos_ = 0;
  }
  void Drain(int64_t clockUs, int64_t, int64_t) override {
    if (eosPending_ && clockUs >= lastQueuedUs_ && drainsSinceEos_++ >= eosAfterDrains) {
      eosPending_ = false;
      if (onEos) onEos(eosGen_);
    }
  }
  bool eosAtClock = false;
  /** With `eosAtClock`: so many more drains before the end is reported (a decoder still emptying). */
  int eosAfterDrains = 0;
  sherpa_onnx::video::preview::VideoRenderStats stats() const override { return {}; }
  void Close() override {}
  /** The frame each run (seek) showed first. */
  std::vector<int64_t> shown;

 private:
  uint64_t shownGen_ = 0;
  bool eosPending_ = false;
  int drainsSinceEos_ = 0;
  uint64_t eosGen_ = 0;
  int64_t lastQueuedUs_ = 0;
};

/**
 * Delivers a clip into a live buffer on SimTime as a realtime ingest does:
 * each picture packet when the newest frame so far is due (counted from the
 * first one), the sound up to 50 ms past it right after. The buffer keeps
 * recording when the clip is in.
 */
class SimProducer {
 public:
  SimProducer(const std::string& path, LiveVideoEntry* live, bool audio = true)
      : live_(live), audio_(audio) {
    opened_ = demux_.Open(path);
    if (!opened_.ok) return;
    if (audio_ && demux_.hasAudio() && demux_.audioTrack()) {
      (void)live_->SetAudioConfig(*demux_.audioTrack());
    }
    opened_ = live_->SetCodecConfig(demux_.track().codec,
                                    demux_.track().codecConfig, demux_.track());
    n_ = demux_.sampleCount();
  }

  const Status& opened() const { return opened_; }

  /** Appends every packet due `elapsedUs` after the first one. */
  void Feed(int64_t elapsedUs) {
    while (i_ < n_) {
      if (!pending_) {
        EncodedPacket pkt;
        if (!demux_.ReadPacket(i_, &pkt).ok) {
          i_ = n_;
          return;
        }
        pending_ = std::move(pkt);
      }
      if (i_ == 0) first_ = pending_->ptsUs;
      const int64_t newest = std::max(newest_, pending_->ptsUs);
      if (newest - first_ > elapsedUs) return;
      newest_ = newest;
      const int64_t pts = pending_->ptsUs;
      (void)live_->AppendPacket(*pending_);
      pending_.reset();
      ++i_;
      while (audio_ && demux_.hasAudio()) {
        EncodedPacket ap;
        if (!demux_.ReadAudioPacket(audioIndex_, &ap).ok) break;
        if (ap.ptsUs > pts + 50000) break;
        (void)live_->AppendAudioPacket(ap);
        ++audioIndex_;
      }
    }
  }

  bool done() const { return i_ >= n_; }
  /** The newest frame delivered (its pts). */
  int64_t newestPtsUs() const { return newest_; }

 private:
  LiveVideoEntry* live_;
  bool audio_;
  FfmpegDemuxer demux_;
  Status opened_ = Status::Ok();
  int64_t n_ = 0;
  int64_t i_ = 0;
  int64_t audioIndex_ = 0;
  int64_t first_ = 0;
  int64_t newest_ = 0;
  std::optional<EncodedPacket> pending_;
};

/** One pump period: the time moves 5 ms, the producer delivers what is due, the pump runs. */
inline void Step(SimTime& t, PreviewPlayer* p, SimProducer* prod, int64_t startNs) {
  t.AdvanceUs(5000);
  if (prod) prod->Feed((t.Now() - startNs) / 1000);
  p->PumpOnce();
}

}  // namespace preview_sim
