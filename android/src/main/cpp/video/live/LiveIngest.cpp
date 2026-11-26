#include "live/LiveIngest.h"

#include "VideoLog.h"
#include "demux/FfmpegDemuxer.h"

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
  int64_t prevPts = 0;
  n = demux.sampleCount();
  int64_t audioIndex = 0;
  for (int64_t i = 0; i < n; ++i) {
    if (auto s = stopped()) return *s;
    EncodedPacket pkt;
    st = demux.ReadPacket(i, &pkt);
    if (!st.ok) {
      return st;
    }
    if (opts.pacing == IngestPacing::Realtime && i > 0) {
      const int64_t dt = pkt.ptsUs - prevPts;
      // Woken early by a finalize or a release.
      if (dt > 0 && !live->SleepWhileRecording(dt, generation)) {
        if (auto s = stopped()) return *s;
      }
    }
    prevPts = pkt.ptsUs;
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
        if (ap.ptsUs > pkt.ptsUs + 50000) break;
        st = live->AppendAudioPacket(ap);
        if (!st.ok) {
          if (auto s = stopped()) return *s;
          return st;
        }
        ++audioIndex;
      }
    }
  }
  VIDEO_LOGI("video.live ingest done frames=%lld", static_cast<long long>(n));
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx
