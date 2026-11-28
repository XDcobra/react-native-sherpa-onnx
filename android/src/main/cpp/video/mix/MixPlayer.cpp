#include "mix/MixPlayer.h"

#include <algorithm>
#include <chrono>

#include "VideoLog.h"
#include "mix/AudioMixer.h"
#include "mix/MixPlan.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

namespace {

// How far the player renders ahead of the playhead: the latency of a live
// plan change, and the cushion against a late wake-up.
constexpr int kAheadMs = 200;
// Output starts once this much is queued.
constexpr int kStartMs = 40;

double NowMs() {
  using namespace std::chrono;
  return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

MixPlayer::MixPlayer(std::shared_ptr<AudioMixer> mixer,
                     std::unique_ptr<preview::IAudioRenderer> output,
                     std::unique_ptr<preview::IPlaybackClock> clock)
    : out_(std::move(output)), clock_(std::move(clock)) {
  if (mixer) {
    rate_ = mixer->sampleRate();
    channels_ = mixer->channels();
    engine_ = mixer->sharedEngine();
    mixerId_ = mixer->id();
  }
  block_ = std::max(1, rate_ / 100);
  pending_.resize(static_cast<size_t>(block_) * static_cast<size_t>(channels_));
  if (out_) {
    // The platform dropped what the output held: the render thread feeds it
    // again from the position.
    out_->onOutputReset = [this] {
      std::lock_guard<std::mutex> lock(cmdMu_);
      refeed_ = true;
      cmdPending_ = true;
      cv_.notify_all();
    };
  }
}

MixPlayer::~MixPlayer() { Stop(); }

Status MixPlayer::Open() {
  if (!out_) return Status::Fail(kErrMixOutputFailed, "no audio output");
  auto st = out_->Open(rate_, channels_);
  if (!st.ok) return Status::Fail(kErrMixOutputFailed, st.errorMessage);
  if (clock_) clock_->SetRate(0, 0);
  run_.store(true);
  thread_ = std::thread([this] { Loop(); });
  return Status::Ok();
}

void MixPlayer::Play() {
  std::lock_guard<std::mutex> lock(cmdMu_);
  wantPlay_ = true;
  playRequested_ = true;
  resumeOnForeground_ = false;
  cmdPending_ = true;
  cv_.notify_all();
}

void MixPlayer::Pause() {
  std::lock_guard<std::mutex> lock(cmdMu_);
  wantPlay_ = false;
  resumeOnForeground_ = false;
  cmdPending_ = true;
  cv_.notify_all();
}

void MixPlayer::AppBackground() {
  std::lock_guard<std::mutex> lock(cmdMu_);
  if (!wantPlay_) return;
  wantPlay_ = false;
  resumeOnForeground_ = true;
  cmdPending_ = true;
  cv_.notify_all();
}

void MixPlayer::AppForeground() {
  std::lock_guard<std::mutex> lock(cmdMu_);
  // A mix that played on in the background (the `audio` background mode) and
  // still runs is left alone: a refeed would cut into its sound. A paused one
  // starts as it is (on the iPhone a mix paused across the background played
  // on every time).
  if (resumeOnForeground_ || (wantPlay_ && clock_ && clock_->Stalled())) refeed_ = true;
  if (resumeOnForeground_) {
    wantPlay_ = true;
    resumeOnForeground_ = false;
  }
  cmdPending_ = true;
  cv_.notify_all();
}

void MixPlayer::Seek(int64_t us) {
  std::lock_guard<std::mutex> lock(cmdMu_);
  wantSeekFrame_ = FramesAt(std::max<int64_t>(0, us), rate_);
  cmdPending_ = true;
  cv_.notify_all();
}

void MixPlayer::SetVolume(float v) {
  std::lock_guard<std::mutex> lock(cmdMu_);
  wantVolume_ = std::clamp(v, 0.f, 1.f);
  cmdPending_ = true;
  cv_.notify_all();
}

void MixPlayer::Stop() {
  if (run_.exchange(false)) {
    {
      std::lock_guard<std::mutex> lock(cmdMu_);
      cv_.notify_all();
    }
    if (thread_.joinable()) thread_.join();
    if (out_) {
      out_->Pause();
      out_->Close();
    }
  } else if (thread_.joinable()) {
    thread_.join();
  }
}

MixPlayerStats MixPlayer::Stats() {
  std::lock_guard<std::mutex> lock(statsMu_);
  return stats_;
}

int64_t MixPlayer::PositionFrames() {
  if (clock_) {
    return FramesAt(clock_->NowMediaUs(), rate_);
  }
  if (!started_) return baseFrame_;
  return baseFrame_ + std::min(out_->HeadPosition(), written_);
}

void MixPlayer::ApplyCommands() {
  bool play;
  bool playRequested;
  bool refeed;
  int64_t seek;
  float volume;
  {
    std::lock_guard<std::mutex> lock(cmdMu_);
    if (!cmdPending_) return;
    cmdPending_ = false;
    play = wantPlay_;
    playRequested = playRequested_;
    playRequested_ = false;
    refeed = refeed_;
    refeed_ = false;
    seek = wantSeekFrame_;
    wantSeekFrame_ = -1;
    volume = wantVolume_;
    wantVolume_ = -1;
  }
  if (!engine_) return;
  if (volume >= 0) out_->SetVolume(volume);
  // Play after the end starts over; any other command after the end (volume,
  // seek) leaves the player where the end left it.
  if (playRequested && ended_ && seek < 0) seek = 0;
  // What the output held may be gone (the app was suspended, the platform
  // flushed it): flushed and fed again from the position, so it starts with one
  // rate change. Setting the rate alone left it stopped after iOS suspended the
  // app. Nothing to do before anything was written, or after the end.
  if (refeed && seek < 0 && !ended_ && (started_ || written_ > 0)) {
    seek = std::clamp<int64_t>(PositionFrames(), 0, std::max<int64_t>(engine_->frames(), 0));
    VIDEO_LOGI("audio.mix id=%s output fed again at %lld ms", mixerId_.c_str(),
               static_cast<long long>(seek * 1000 / rate_));
  }
  if (seek >= 0) RestartAt(seek);
  if (play && !playing_) {
    playing_ = true;
    if (started_) {
      if (clock_) {
        clock_->SetRate(1, PositionFrames() * 1000000LL / rate_);
      } else {
        out_->Start();
      }
    }
  } else if (!play && playing_) {
    playing_ = false;
    if (started_) {
      if (clock_) {
        clock_->SetRate(0, PositionFrames() * 1000000LL / rate_);
      } else {
        out_->Pause();
      }
    }
  }
}

void MixPlayer::RestartAt(int64_t frame) {
  if (!engine_) return;
  out_->Pause();
  out_->Flush(0);
  engine_->RequestSeek(frame);
  // The engine moves its playhead at its next block; until then its cursor
  // still says where it was (e.g. the end, for a play after the end).
  seekPending_ = frame;
  baseFrame_ = frame;
  written_ = 0;
  pendingFrames_ = 0;
  pendingOffset_ = 0;
  endFrame_ = -1;
  started_ = false;
  ended_ = false;
  starved_ = false;
  if (clock_) clock_->SetRate(0, frame * 1000000LL / rate_);
}

void MixPlayer::Fill() {
  if (!engine_) return;
  MixEngine& engine = *engine_;
  if (endFrame_ >= 0 && seekPending_ < 0 && engine.hasPendingPlan()) {
    // The output holds the end's silence and renders nothing more, so the
    // engine would never take a plan published now: take it (an empty block),
    // and when it is longer, drop the queued silence and play on from here.
    engine.Render(pending_.data(), 0);
    if (engine.cursor() < engine.frames()) {
      RestartAt(std::min(PositionFrames(), endFrame_));
      return;
    }
  }
  const int64_t aheadMax = static_cast<int64_t>(rate_) * kAheadMs / 1000;
  bool atEnd = false;
  bool refused = false;
  for (int guard = 0; guard < 64; ++guard) {
    if (pendingFrames_ == 0) {
      const int64_t at = seekPending_ >= 0 ? seekPending_ : engine.cursor();
      const int64_t total = engine.frames();
      if (baseFrame_ + written_ - PositionFrames() >= aheadMax) break;
      if (engine.swaps() > 0 && at >= total) {
        // The mix is written: keep the output fed with silence until the
        // playhead reaches the end, so it never runs dry (which the
        // platform would count as an underrun) before it is paused.
        atEnd = true;
        if (endFrame_ < 0) endFrame_ = baseFrame_ + written_;
        std::fill(pending_.begin(), pending_.end(), 0.f);
        pendingFrame_ = baseFrame_ + written_;
        pendingFrames_ = block_;
        pendingOffset_ = 0;
        continue;
      }
      int n = block_;
      if (engine.swaps() > 0) n = static_cast<int>(std::min<int64_t>(n, total - at));
      const double t0 = NowMs();
      pendingFrame_ = engine.Render(pending_.data(), n);
      seekPending_ = -1;
      const double dt = NowMs() - t0;
      pendingFrames_ = n;
      pendingOffset_ = 0;
      std::lock_guard<std::mutex> lock(statsMu_);
      ++stats_.blocks;
      renderMsSum_ += dt;
      stats_.renderMsMean = renderMsSum_ / static_cast<double>(stats_.blocks);
      stats_.renderMsMax = std::max(stats_.renderMsMax, dt);
    }
    const int left = pendingFrames_ - pendingOffset_;
    const int64_t ptsUs = (pendingFrame_ + pendingOffset_) * 1000000LL / rate_;
    const int w = out_->Write(pending_.data() + static_cast<size_t>(pendingOffset_) * channels_,
                              left, ptsUs);
    if (w <= 0) {
      refused = true;
      break;
    }
    pendingOffset_ += w;
    written_ += w;
    if (pendingOffset_ >= pendingFrames_) {
      pendingFrames_ = 0;
      pendingOffset_ = 0;
    }
  }
  const int64_t startAt = static_cast<int64_t>(rate_) * kStartMs / 1000;
  // Start once enough is queued, or when the output takes no more before it
  // plays (the sample buffer renderer holds back until its clock runs).
  if (endFrame_ >= 0) atEnd = true;
  if (!started_ && written_ > 0 && (written_ >= startAt || atEnd || refused)) {
    started_ = true;
    if (clock_) {
      clock_->SetRate(1, baseFrame_ * 1000000LL / rate_);
    } else {
      out_->Start();
    }
  }
  const int64_t pos = PositionFrames();
  const int64_t writeEnd = baseFrame_ + written_;
  const int64_t ahead = writeEnd - pos;
  if (started_ && !atEnd) {
    if (ahead <= 0) {
      if (!starved_) {
        starved_ = true;
        std::lock_guard<std::mutex> lock(statsMu_);
        ++stats_.underruns;
      }
    } else if (ahead > block_) {
      starved_ = false;
    }
  }
  if (atEnd && started_ && pos >= endFrame_) {
    ended_ = true;
    playing_ = false;
    {
      // The end stops the play: a later command other than `Play` must not
      // start it again.
      std::lock_guard<std::mutex> lock(cmdMu_);
      if (!playRequested_) wantPlay_ = false;
    }
    if (clock_) {
      clock_->SetRate(0, endFrame_ * 1000000LL / rate_);
    } else {
      out_->Pause();
    }
  }
}

void MixPlayer::Loop() {
  while (run_.load()) {
    ApplyCommands();
    if (playing_) Fill();
    {
      const int64_t pos = PositionFrames();
      std::lock_guard<std::mutex> lock(statsMu_);
      stats_.state = ended_ ? "ended" : playing_ ? "playing" : "paused";
      const int64_t total = engine_ ? engine_->frames() : 0;
      stats_.positionUs = std::clamp<int64_t>(pos, 0, std::max<int64_t>(total, 0)) *
                          1000000LL / rate_;
      stats_.durationUs = total * 1000000LL / rate_;
      stats_.aheadMs = static_cast<double>(std::max<int64_t>(0, baseFrame_ + written_ - pos)) *
                       1000.0 / rate_;
      stats_.outputUnderruns = out_->UnderrunCount();
      stats_.planSwaps = engine_ ? engine_->swaps() : 0;
      // A device run reads these from the log (one line every 10 s of playing).
      if (playing_ && engine_ && NowMs() - lastLogMs_ >= 10000) {
        lastLogMs_ = NowMs();
        VIDEO_LOGI(
            "audio.mix stats id=%s pos=%lld underruns=%lld output=%lld ahead=%.1f "
            "renderMean=%.3f renderMax=%.3f blocks=%lld swaps=%llu",
            mixerId_.c_str(), static_cast<long long>(stats_.positionUs / 1000),
            static_cast<long long>(stats_.underruns),
            static_cast<long long>(stats_.outputUnderruns), stats_.aheadMs,
            stats_.renderMsMean, stats_.renderMsMax, static_cast<long long>(stats_.blocks),
            static_cast<unsigned long long>(stats_.planSwaps));
      }
    }
    std::unique_lock<std::mutex> lock(cmdMu_);
    cv_.wait_for(lock, std::chrono::milliseconds(playing_ ? 5 : 50),
                 [this] { return cmdPending_ || !run_.load(); });
  }
}

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
