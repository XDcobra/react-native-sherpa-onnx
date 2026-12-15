#include "live/LiveVideoEntry.h"

#include "VideoLog.h"
#include "VideoRegistry.h"
#include "codec/CodecTypes.h"
#include "core/MemoryBudget.h"
#include "core/Uuid.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

namespace sherpa_onnx {
namespace video {

Status ParseLiveVideoOptions(double ringMs, int retentionMode,
                             double retentionMs,
                             const std::string& retentionPath,
                             LiveVideoOptions* out) {
  LiveVideoOptions opts;
  // The ring capacity crosses in ms (policy); the rings keep µs.
  if (std::isfinite(ringMs) && ringMs > 0) {
    opts.ringUs = std::llround(ringMs * 1000.0);
  }
  switch (retentionMode) {
    case 0:
      opts.spool.mode = SpoolRetentionMode::Session;
      break;
    case 1:
      opts.spool.mode = SpoolRetentionMode::None;
      break;
    case 2:
      if (!std::isfinite(retentionMs) || retentionMs <= 0) {
        return Status::Fail(kErrInvalidArgument,
                            "retention.maxMs must be a finite number > 0");
      }
      // The spool keeps seconds internally.
      opts.spool.mode = SpoolRetentionMode::MaxSeconds;
      opts.spool.maxSeconds = retentionMs / 1000.0;
      break;
    case 3:
      if (retentionPath.empty()) {
        return Status::Fail(kErrInvalidArgument,
                            "retention.directory is required");
      }
      opts.spool.mode = SpoolRetentionMode::Path;
      opts.spool.directory = retentionPath;
      break;
    default:
      return Status::Fail(kErrInvalidArgument, "unknown retention mode");
  }
  if (out != nullptr) {
    *out = opts;
  }
  return Status::Ok();
}

std::shared_ptr<LiveVideoEntry> LiveVideoEntry::Create(
    const LiveVideoOptions& opts, const std::string& cacheDir) {
  auto e = std::make_shared<LiveVideoEntry>();
  e->id_ = "vid_live_" + UuidV4();
  e->kind_ = VideoKind::Live;
  e->opts_ = opts;
  e->cacheDir_ = cacheDir;
  e->cache_ = std::make_shared<DecodedFrameCache>();
  e->cache_->SetCacheDir(cacheDir, e->id_);
  int64_t ringBytes = opts.ringMaxBytes;
  if (ringBytes <= 0) {
    ringBytes = MemoryBudget::DefaultRingMaxBytes(
        MemoryBudget::Instance().ramClass());
  }
  e->ring_.Configure(opts.ringUs, ringBytes);
  e->audioRing_.Configure(opts.ringUs, ringBytes / 4);
  return e;
}

Status LiveVideoEntry::SetCodecConfig(VideoCodec codec,
                                      std::vector<uint8_t> config,
                                      const VideoTrackInfo& track) {
  std::lock_guard<std::mutex> lock(mu_);
  if (state_ != VideoBufferState::Recording) {
    return Status::Fail(kErrInvalidState, "not recording");
  }
  track_ = track;
  track_.codec = codec;
  track_.codecConfig = std::move(config);
  codecSet_ = true;
  // Bounds the duration of the latest frame, so the edge (the timeline's
  // end) is a frame interval after it from the first frames on.
  int64_t nominalUs = 0;
  if (track_.nominalFps.num > 0 && track_.nominalFps.den > 0) {
    nominalUs = 1'000'000LL * track_.nominalFps.den / track_.nominalFps.num;
  }
  timeline_.SetNominalFrameIntervalUs(nominalUs);
  if (opts_.spool.mode != SpoolRetentionMode::None) {
    if (opts_.spool.directory.empty()) {
      opts_.spool.directory = cacheDir_;
    }
    auto st = spool_.Open(cacheDir_, id_, track_, opts_.spool,
                         audio_ ? &*audio_ : nullptr);
    if (!st.ok) {
      EmitLocked("spoolError", CountsJsonLocked(true));
    } else {
      // A low-space fallback may already have queued an error during Open.
      EmitSpoolEventsLocked();
    }
  }
  return Status::Ok();
}

Status LiveVideoEntry::SetAudioConfig(const AudioTrackInfo& audio) {
  std::lock_guard<std::mutex> lock(mu_);
  if (state_ != VideoBufferState::Recording) {
    return Status::Fail(kErrInvalidState, "not recording");
  }
  audio_ = audio;
  return Status::Ok();
}

Status LiveVideoEntry::AppendPacket(const EncodedPacket& pkt) {
  std::lock_guard<std::mutex> lock(mu_);
  if (state_ != VideoBufferState::Recording) {
    return Status::Fail(kErrInvalidState, "append after finish");
  }
  const int64_t framesBefore = timeline_.frameCount();
  auto st = ring_.Append(pkt, &timeline_);
  if (!st.ok) {
    return st;
  }
  const bool appended = timeline_.frameCount() > framesBefore;
  // The spool holds what the timeline holds (index for index): not the
  // packets the ring drops before the first keyframe.
  if (appended && spool_.active()) {
    spool_.Enqueue(pkt);
  }
  ++appendGen_;
  cv_.notify_all();
  if (appended) {
    EmitLocked("packetsAppended", CountsJsonLocked(true));
    // A keyframe after the first closes the GOP before it.
    if ((pkt.flags & kSampleKey) != 0) {
      if (openGop_) EmitLocked("gopCommitted", CountsJsonLocked(false));
      openGop_ = true;
    }
  }
  EmitSpoolEventsLocked();
  audioRing_.EvictBefore(ring_.rangeUs().startUs);
  return Status::Ok();
}

std::string LiveVideoEntry::CountsJsonLocked(bool withTotal) const {
  // The same edge as Info().liveEdgeUs.
  std::string json = "{\"liveEdgeUs\":" + std::to_string(EdgeLocked()) +
                     ",\"frameCount\":" + std::to_string(timeline_.frameCount());
  if (withTotal) {
    json += ",\"totalFramesWritten\":" +
            std::to_string(timeline_.frameCount() + ring_.droppedBeforeKey());
  }
  return json + "}";
}

void LiveVideoEntry::EmitLocked(const std::string& type,
                                const std::string& json) {
  if (eventFn_) {
    eventFn_(type);
  }
  VideoRegistry::Instance().Emit(type, id_, json);
}

void LiveVideoEntry::EmitSpoolEventsLocked() {
  for (const auto& ev : spool_.TakeEvents()) {
    const int64_t written = timeline_.frameCount() + ring_.droppedBeforeKey();
    EmitLocked(ev.type,
               "{\"totalFramesWritten\":" + std::to_string(written) + "}");
  }
}

Status LiveVideoEntry::AppendAudioPacket(const EncodedPacket& pkt) {
  std::lock_guard<std::mutex> lock(mu_);
  if (state_ != VideoBufferState::Recording) {
    return Status::Fail(kErrInvalidState, "append after finish");
  }
  if (!audio_) {
    return Status::Fail(kErrNoAudioTrack, "no audio config");
  }
  auto st = audioRing_.Append(pkt, &audioTimeline_);
  if (!st.ok) return st;
  if (spool_.active()) {
    spool_.EnqueueAudio(pkt);
  }
  ++appendGen_;
  cv_.notify_all();
  // A spool error on an audio write is not held back until the next frame.
  EmitSpoolEventsLocked();
  return Status::Ok();
}

Status LiveVideoEntry::Finish() {
  std::lock_guard<std::mutex> lock(mu_);
  VideoBufferState expected = VideoBufferState::Recording;
  if (state_ != expected) {
    return Status::Fail(kErrInvalidState, "finish");
  }
  state_ = VideoBufferState::Finished;
  spool_.Finish();
  cv_.notify_all();
  EmitSpoolEventsLocked();
  // The last GOP is complete now.
  if (openGop_) {
    EmitLocked("gopCommitted", CountsJsonLocked(false));
    openGop_ = false;
  }
  EmitLocked("finished",
             "{\"frameCount\":" + std::to_string(timeline_.frameCount()) + "}");
  VIDEO_LOGI("video.live finished %s", id_.c_str());
  return Status::Ok();
}

int64_t LiveVideoEntry::EdgeLocked() const { return timeline_.endUs(); }

// What can still be read: the ring plus the spool. Frames the ring dropped
// and the spool does not hold (retention 'none', or past a maxSeconds spool)
// are not seekable; the end is the live edge.
TimeRange LiveVideoEntry::SeekableLocked() const {
  TimeRange r;
  r.endUs = EdgeLocked();
  r.startUs = timeline_.startUs();
  if (timeline_.frameCount() == 0) return r;
  const TimeRange ring = ring_.rangeUs();
  int64_t start = ring.startUs;
  bool any = ring_.lastIndex() >= ring_.firstIndex();
  if (spool_.active() && spool_.presentationCount() > 0) {
    const TimeRange sp = spool_.rangeUs();
    start = any ? std::min(start, sp.startUs) : sp.startUs;
    any = true;
  }
  if (any) r.startUs = std::max(r.startUs, start);
  return r;
}

TimeRange LiveVideoEntry::SeekableRangeUs() const {
  std::lock_guard<std::mutex> lock(mu_);
  return SeekableLocked();
}

int64_t LiveVideoEntry::LiveEdgeUs() const {
  std::lock_guard<std::mutex> lock(mu_);
  return EdgeLocked();
}

int64_t LiveVideoEntry::NewestFramePtsUs() const {
  std::lock_guard<std::mutex> lock(mu_);
  const int64_t n = timeline_.frameCount();
  if (n == 0) return 0;
  // The last in presentation order: the latest frame, not the one delivered
  // last (with B-frames that is often an earlier one).
  SampleEntry s;
  if (!timeline_.Get(n - 1, &s).ok) return 0;
  return s.ptsUs;
}

bool LiveVideoEntry::HasCodecConfig() const {
  std::lock_guard<std::mutex> lock(mu_);
  return codecSet_;
}

VideoTrackInfo LiveVideoEntry::TrackSnapshot() const {
  std::lock_guard<std::mutex> lock(mu_);
  return track_;
}

bool LiveVideoEntry::SleepWhileRecording(int64_t us, uint64_t generationAtStart) {
  std::unique_lock<std::mutex> lock(mu_);
  cv_.wait_for(lock, std::chrono::microseconds(us > 0 ? us : 0), [&] {
    return state_ != VideoBufferState::Recording ||
           generation() != generationAtStart;
  });
  return state_ == VideoBufferState::Recording &&
         generation() == generationAtStart;
}

bool LiveVideoEntry::TryBeginIngest() {
  bool expected = false;
  return ingesting_.compare_exchange_strong(expected, true);
}

void LiveVideoEntry::EndIngest() { ingesting_.store(false); }

VideoBufferInfo LiveVideoEntry::Info() const {
  std::lock_guard<std::mutex> lock(mu_);
  VideoBufferInfo i;
  i.bufferId = id_;
  i.kind = VideoKind::Live;
  i.state = state_;
  i.storageKind =
      spool_.active() ? VideoStorageKind::Spool : VideoStorageKind::Ring;
  i.track = track_;
  i.frameCount = timeline_.frameCount();
  i.frameCountExact = true;
  i.seekableRange = SeekableLocked();
  i.ringRange = ring_.rangeUs();
  i.spoolRange = spool_.rangeUs();
  i.liveEdgeUs = EdgeLocked();
  i.totalFramesWritten = timeline_.frameCount() + ring_.droppedBeforeKey();
  i.ringEvictedFrames = ring_.evictedFrames();
  i.hasActiveSpool = spool_.active();
  if (audio_) {
    i.audio = audio_;
    // As for a file: the audio starts at its first real sample (the encoder
    // priming of the stream's first packet is not sound) and ends where its
    // newest packet ends. Audio the buffer dropped is not in the range: it then
    // starts at the oldest packet it holds.
    i.audioRange.endUs = audioTimeline_.endUs();
    const int64_t heldUs = HeldAudioStartUs(*this);
    i.audioRange.startUs = heldUs != INT64_MIN ? heldUs : i.audioRange.endUs;
    i.audioPacketsWritten = audioTimeline_.size();
  }
  if (!lastDecision_.provider.empty()) {
    i.decoderJson = sherpa_onnx::codec::DecisionToJson(lastDecision_);
  }
  return i;
}

Status LiveVideoEntry::ReadAudioPacket(int64_t index, EncodedPacket* out) {
  if (audioRing_.Contains(index)) {
    return audioRing_.Read(index, out);
  }
  if (spool_.active()) {
    return spool_.ReadAudio(index, out);
  }
  return Status::Fail(kErrFrameEvicted, "audio evicted");
}

int64_t LiveVideoEntry::OldestAudioPacketIndex() const {
  int64_t oldest = audioTimeline_.size();
  if (audioRing_.lastIndex() >= audioRing_.firstIndex()) {
    oldest = std::min(oldest, audioRing_.firstIndex());
  }
  if (spool_.active() && spool_.audioCount() > 0) {
    oldest = std::min(oldest, spool_.firstAudioIndex());
  }
  return oldest;
}

Status LiveVideoEntry::GetSample(int64_t decodeIndex, SampleEntry* out) const {
  const int64_t p = timeline_.PresentationOfDecode(decodeIndex);
  return timeline_.Get(p, out);
}

// The ring and the spool hold the packets in the order they came, which is
// the decode order: both are read by decode index.
Status LiveVideoEntry::ReadPacket(int64_t decodeIndex, EncodedPacket* out) {
  // Past the newest packet is the live tail (more may come), not an eviction.
  if (decodeIndex < 0 || decodeIndex >= timeline_.frameCount()) {
    return Status::Fail(kErrFrameOutOfRange, "decode index");
  }
  if (ring_.Contains(decodeIndex)) {
    return ring_.Read(decodeIndex, out);
  }
  if (spool_.active()) {
    return spool_.Read(decodeIndex, out);
  }
  Status st = Status::Fail(kErrFrameEvicted, "evicted");
  st.errorMessage = "VIDEO_FRAME_EVICTED";
  return st;
}

void LiveVideoEntry::WaitAppend(int timeoutMs) {
  std::unique_lock<std::mutex> lock(mu_);
  const uint64_t g = appendGen_;
  cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
    return appendGen_ != g || state_ == VideoBufferState::Finished;
  });
}

void LiveVideoEntry::NotifyReaders() {
  // Under the lock: a waiter between its check and its wait still wakes.
  std::lock_guard<std::mutex> lock(mu_);
  cv_.notify_all();
}

}  // namespace video
}  // namespace sherpa_onnx
