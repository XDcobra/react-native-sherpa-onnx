#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "VideoEntry.h"
#include "core/PacketSource.h"
#include "live/AudioPacketRing.h"
#include "live/EncodedPacketRing.h"
#include "live/PacketSpool.h"

namespace sherpa_onnx {
namespace video {

struct LiveVideoOptions {
  /** How much media the packet ring keeps (µs, default 10 s). */
  int64_t ringUs = 10000000;
  int64_t ringMaxBytes = 0;  // 0 = ram-class default
  SpoolOptions spool;
};

/**
 * The bridges' `createEmptyLiveVideoBuffer` options. `ringMs` (> 0, else the
 * 10 s default). `retentionMode`: 0 session, 1 none, 2 maxDuration
 * (`retentionMs` finite and > 0), 3 path (`retentionPath` not empty).
 * `kErrInvalidArgument` for anything else.
 */
Status ParseLiveVideoOptions(double ringMs, int retentionMode,
                             double retentionMs,
                             const std::string& retentionPath,
                             LiveVideoOptions* out);

class LiveVideoEntry : public VideoEntry, public PacketSource {
 public:
  static std::shared_ptr<LiveVideoEntry> Create(const LiveVideoOptions& opts,
                                                const std::string& cacheDir);

  Status SetCodecConfig(VideoCodec codec, std::vector<uint8_t> config,
                        const VideoTrackInfo& track);
  Status SetAudioConfig(const AudioTrackInfo& audio);
  Status AppendPacket(const EncodedPacket& pkt);
  Status AppendAudioPacket(const EncodedPacket& pkt);
  Status Finish();

  VideoBufferInfo Info() const override;
  PacketSource* packets() override { return this; }
  const Timeline* timeline() const override { return &timeline_; }
  std::shared_ptr<DecodedFrameCache> cache() override { return cache_; }
  VideoBufferState state() const override { return state_; }

  const AudioTrackInfo* audioTrack() const override {
    return audio_ ? &*audio_ : nullptr;
  }
  const AudioTimeline* audioTimeline() const override {
    return audio_ ? &audioTimeline_ : nullptr;
  }
  Status ReadAudioPacket(int64_t index, EncodedPacket* out) override;
  /** The oldest audio packet the ring or the spool still holds. */
  int64_t OldestAudioPacketIndex() const override;

  const VideoTrackInfo& track() const override { return track_; }
  int64_t sampleCount() const override { return timeline_.frameCount(); }
  Status GetSample(int64_t decodeIndex, SampleEntry* out) const override;
  Status ReadPacket(int64_t decodeIndex, EncodedPacket* out) override;

  bool isFinished() const { return state_ == VideoBufferState::Finished; }
  EncodedPacketRing& ring() { return ring_; }
  PacketSpool& spool() { return spool_; }
  Timeline& mutableTimeline() { return timeline_; }

  void WaitAppend(int timeoutMs);
  void NotifyReaders();

  /** `Info().seekableRange` without the rest: what the ring and the spool still hold. */
  TimeRange SeekableRangeUs() const;
  /**
   * `Info().liveEdgeUs` without the rest: where the latest frame ends, which
   * is its presentation time plus a frame interval of the frames before it
   * (`EdgeLocked`).
   */
  int64_t LiveEdgeUs() const;
  /**
   * The presentation time of the latest frame (the last in presentation
   * order; with B-frames not the one delivered last). 0 without frames.
   */
  int64_t NewestFramePtsUs() const;
  /** The producer set the stream's codec config (`SetCodecConfig`): a renderer can be made for it. */
  bool HasCodecConfig() const;
  /** A copy of the track, taken under the lock `SetCodecConfig` writes it with. */
  VideoTrackInfo TrackSnapshot() const;

  /**
   * Waits `us` (a realtime ingest's pacing) unless the buffer stops recording
   * or is released (its generation moves) first. True when it still records.
   */
  bool SleepWhileRecording(int64_t us, uint64_t generationAtStart);
  /** One file ingest at a time: false while another one runs into this buffer. */
  bool TryBeginIngest();
  void EndIngest();

  /**
   * Test hook: called with each event type the buffer emits (packetsAppended,
   * gopCommitted, spoolOverflow, spoolError, finished), under the buffer's lock.
   */
  using EventFn = std::function<void(const std::string& type)>;
  void SetEventFn(EventFn fn) { eventFn_ = std::move(fn); }

 private:
  TimeRange SeekableLocked() const;
  /**
   * The live edge, and for a finished buffer its one end: the timeline's end
   * (`Timeline::endUs`), the latest frame's presentation time plus the
   * shortest step among the latest frames, bounded by the stream's nominal
   * frame interval (set with the codec config); 33.333 ms without either.
   * With B-frames the frame delivered last is not the latest one, and after
   * a gap in the picture (a stalled producer) the step before the newest
   * frame is the gap; neither moves the edge past a frame after the latest
   * frame. The export, frame access and the audio paths read the same end.
   */
  int64_t EdgeLocked() const;
  /** `{liveEdgeUs, frameCount[, totalFramesWritten]}` of the timeline now. */
  std::string CountsJsonLocked(bool withTotal) const;
  void EmitLocked(const std::string& type, const std::string& json);
  /** Delivers the spool's queued spoolOverflow / spoolError events. */
  void EmitSpoolEventsLocked();

  LiveVideoOptions opts_;
  std::string cacheDir_;
  VideoTrackInfo track_;
  std::optional<AudioTrackInfo> audio_;
  AudioTimeline audioTimeline_;
  AudioPacketRing audioRing_;
  uint64_t appendGen_ = 0;
  Timeline timeline_;
  EncodedPacketRing ring_;
  PacketSpool spool_;
  VideoBufferState state_ = VideoBufferState::Recording;
  bool codecSet_ = false;
  /** A keyframe is in: the next keyframe (or the finish) commits its GOP. */
  bool openGop_ = false;
  EventFn eventFn_;
  std::condition_variable cv_;
  std::atomic<bool> ingesting_{false};
};

}  // namespace video
}  // namespace sherpa_onnx
