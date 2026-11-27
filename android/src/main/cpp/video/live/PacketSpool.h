#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "VideoTypes.h"
#include "core/FileIo.h"

namespace sherpa_onnx {
namespace video {

enum class SpoolRetentionMode { Session, None, MaxSeconds, Path };

struct SpoolOptions {
  SpoolRetentionMode mode = SpoolRetentionMode::Session;
  /**
   * MaxSeconds: the spool keeps at least the newest `maxSeconds` (> 0) and
   * deletes older data in whole segments. A segment starts on the first
   * keyframe a quarter of the cap after the previous one, so it holds up to
   * the cap plus max(cap / 4, keyframe interval).
   */
  double maxSeconds = 0;
  std::string directory;
  int64_t segmentSeconds = 10;
  int64_t segmentMaxBytes = 256LL * 1024 * 1024;
};

struct SpoolEvent {
  std::string type;  // spoolError, spoolOverflow
  std::string message;
};

class PacketSpool {
 public:
  ~PacketSpool();
  Status Open(const std::string& cacheDir, const std::string& uuid,
              const VideoTrackInfo& track, const SpoolOptions& opts,
              const AudioTrackInfo* audio = nullptr);
  /**
   * Non-blocking enqueue of the next packet in decode order (the caller
   * spools exactly the packets its timeline holds, in the order they came).
   * Overflow drops until next key + discontinuity. A MaxSeconds spool
   * deletes its oldest segments here (event `spoolOverflow`).
   */
  Status Enqueue(const EncodedPacket& pkt);
  Status EnqueueAudio(const EncodedPacket& pkt);
  /**
   * By decode index (the timeline's decode order). `kErrFrameEvicted` for an
   * index a MaxSeconds spool deleted.
   */
  Status Read(int64_t decodeIndex, EncodedPacket* out);
  Status ReadAudio(int64_t index, EncodedPacket* out);
  /** Audio records held (after MaxSeconds deletions), from `firstAudioIndex`. */
  int64_t audioCount() const;
  int64_t firstAudioIndex() const;
  Status Finish();
  void CloseAndDelete();
  bool active() const;
  /**
   * Presentation times of the first frame still held (a keyframe) and the
   * latest one (with B-frames not the last packet's).
   */
  TimeRange rangeUs() const;
  bool Recover();
  std::vector<SpoolEvent> TakeEvents();
  /** Frames still held (after MaxSeconds deletions). */
  int64_t presentationCount() const;

 private:
  struct Segment {
    std::string path;
    int fd = -1;
    int64_t bytes = 0;
    int64_t startPres = 0;
    int64_t count = 0;       // video records
    int64_t audioCount = 0;  // audio records
    int64_t startUs = 0;     // pts of its first video record
  };

  Status WriteRecord(int fd, const EncodedPacket& pkt, int64_t* offset);
  Status WriteHeader(int fd, const VideoTrackInfo& track);
  /** Opens the next segment file (names never repeat within a spool). */
  Status OpenSegmentLocked(Segment* seg);
  /** Segment length that starts a new segment at the next keyframe. */
  int64_t SegmentSpanUsLocked() const;
  /** MaxSeconds: deletes the oldest segments the newer ones make redundant. */
  void EvictLocked();
  Segment& SegmentOfLocked(int absoluteNo);

  mutable std::mutex mu_;
  SpoolOptions opts_;
  VideoTrackInfo track_;
  std::string dir_;
  std::string uuid_;
  std::vector<Segment> segments_;
  // Per record still held: file offset and absolute segment number. Index 0
  // is decode index `firstPres_` (audio: `firstAudio_`).
  std::vector<int64_t> offsets_;
  std::vector<int> segmentOf_;
  std::vector<int64_t> audioOffsets_;
  std::vector<int> audioSegmentOf_;
  int64_t firstPres_ = 0;
  int64_t firstAudio_ = 0;
  int firstSegmentNo_ = 0;  // absolute number of segments_.front()
  int nextSegmentNo_ = 0;
  std::optional<AudioTrackInfo> audio_;
  std::vector<EncodedPacket> queue_;
  std::vector<SpoolEvent> events_;
  bool active_ = false;
  bool overflow_ = false;
  int64_t nextPres_ = 0;
  TimeRange range_{};
};

}  // namespace video
}  // namespace sherpa_onnx
