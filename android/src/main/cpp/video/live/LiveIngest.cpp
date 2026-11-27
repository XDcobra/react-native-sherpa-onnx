#include "live/LiveIngest.h"

#include "VideoLog.h"
#include "demux/FfmpegDemuxer.h"

#include <algorithm>
#include <chrono>
#include <optional>

namespace sherpa_onnx {
namespace video {

namespace {

// Holds the buffer's one ingest slot for the length of a run.
class IngestSlot {
 public:
  explicit IngestSlot(LiveVideoEntry* live)
      : live_(live), held_(live->TryBeginIngest()) {}
  ~IngestSlot() {
    if (held_) live_->EndIngest();
  }
  IngestSlot(const IngestSlot&) = delete;
  IngestSlot& operator=(const IngestSlot&) = delete;
  bool held() const { return held_; }

 private:
  LiveVideoEntry* live_;
  bool held_;
};

// Audio goes in up to this far ahead of the frame just appended, so the sound
// of a frame is there when the frame is.
constexpr int64_t kAudioLeadUs = 50000;

}  // namespace

Status LiveIngest::Run(const std::string& path, LiveVideoEntry* live,
                       const LiveIngestOptions& opts) {
  if (live == nullptr) {
    return Status::Fail(kErrInvalidArgument, "live");
  }
  IngestSlot slot(live);
  if (!slot.held()) {
    return Status::Fail(kErrInvalidState,
                        "an ingest into this live buffer is still running");
  }
  if (live->state() != VideoBufferState::Recording) {
    return Status::Fail(kErrInvalidState, "ingest into a finished live buffer");
  }
  // A release bumps the buffer's generation: the ingest stops with it.
  const uint64_t generation = live->generation();
  int64_t appended = 0;
  int64_t n = 0;
  // finalizeLiveVideoBuffer stops the ingest: what is in so far stays, and the
  // run ends without an error. A release ends it with VIDEO_BUFFER_NOT_FOUND.
  const auto stopped = [&]() -> std::optional<Status> {
    if (live->generation() != generation) {
      return Status::Fail(kErrBufferNotFound,
                          "live buffer released during ingest");
    }
    if (live->state() != VideoBufferState::Recording) {
      VIDEO_LOGI("video.live ingest stopped by finalize after %lld of %lld frames",
                 static_cast<long long>(appended), static_cast<long long>(n));
      return Status::Ok();
    }
    return std::nullopt;
  };
  FfmpegDemuxer demux;
  auto st = demux.Open(path);
  if (!st.ok) {
    return st;
  }
  if (auto s = stopped()) return *s;
  if (opts.includeAudio && demux.hasAudio() && demux.audioTrack()) {
    (void)live->SetAudioConfig(*demux.audioTrack());
  }
  st = live->SetCodecConfig(demux.track().codec, demux.track().codecConfig,
                            demux.track());
  if (!st.ok) {
    return st;
  }
  // Realtime pacing: each packet is due when the newest frame so far is due,
  // counted from the first one on the wall clock. Packets come in decode
  // order: with B-frames their presentation times go back and forth, and
  // sleeping each forward step (skipping the steps back) slept ~1.75x the
  // clip's duration. A fixed schedule also keeps the sleeps' overshoot from
  // adding up.
  using SteadyClock = std::chrono::steady_clock;
  const SteadyClock::time_point wallStart = SteadyClock::now();
  int64_t firstPts = 0;
  int64_t newestPts = 0;
  n = demux.sampleCount();
  int64_t audioIndex = 0;
  for (int64_t i = 0; i < n; ++i) {
    if (auto s = stopped()) return *s;
    EncodedPacket pkt;
    st = demux.ReadPacket(i, &pkt);
    if (!st.ok) {
      return st;
    }
    if (opts.pacing == IngestPacing::Realtime) {
      if (i == 0) {
        firstPts = newestPts = pkt.ptsUs;
      } else {
        newestPts = std::max(newestPts, pkt.ptsUs);
      }
      const int64_t dueUs = newestPts - firstPts;
      const int64_t elapsedUs =
          std::chrono::duration_cast<std::chrono::microseconds>(
              SteadyClock::now() - wallStart)
              .count();
      // Woken early by a finalize or a release.
      if (dueUs > elapsedUs &&
          !live->SleepWhileRecording(dueUs - elapsedUs, generation)) {
        if (auto s = stopped()) return *s;
      }
    }
    st = live->AppendPacket(pkt);
    if (!st.ok) {
      if (auto s = stopped()) return *s;
      return st;
    }
    ++appended;
    if (opts.includeAudio && demux.hasAudio()) {
      while (true) {
        EncodedPacket ap;
        auto ast = demux.ReadAudioPacket(audioIndex, &ap);
        if (!ast.ok) break;
        if (ap.ptsUs > pkt.ptsUs + kAudioLeadUs) break;
        st = live->AppendAudioPacket(ap);
        if (!st.ok) {
          if (auto s = stopped()) return *s;
          return st;
        }
        ++audioIndex;
      }
    }
  }
  // The audio after the last frame: with a frame interval above the lead (a
  // clip under about 14 fps), or sound that goes on after the picture. A
  // realtime ingest appends it at its time, with the same lead.
  if (opts.includeAudio && demux.hasAudio()) {
    while (true) {
      if (auto s = stopped()) return *s;
      EncodedPacket ap;
      if (!demux.ReadAudioPacket(audioIndex, &ap).ok) break;
      if (opts.pacing == IngestPacing::Realtime) {
        const int64_t dueUs = ap.ptsUs - kAudioLeadUs - firstPts;
        const int64_t elapsedUs =
            std::chrono::duration_cast<std::chrono::microseconds>(
                SteadyClock::now() - wallStart)
                .count();
        if (dueUs > elapsedUs &&
            !live->SleepWhileRecording(dueUs - elapsedUs, generation)) {
          if (auto s = stopped()) return *s;
        }
      }
      st = live->AppendAudioPacket(ap);
      if (!st.ok) {
        if (auto s = stopped()) return *s;
        return st;
      }
      ++audioIndex;
    }
  }
  VIDEO_LOGI("video.live ingest done frames=%lld audio=%lld",
             static_cast<long long>(n), static_cast<long long>(audioIndex));
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx
