#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

/**
 * Presentation-ordered view of samples: every index this class takes or
 * returns is a presentation index (frames sorted by pts), unless it is named
 * a decode index.
 *
 * Offline: immutable after open (`AssignImmutable`, presentation order in);
 * decode order follows the dts.
 *
 * Live: `Append` takes the frames in the order they arrive, which is their
 * decode order (with B-frames the pts go back and forth). Each frame takes
 * its presentation position as it arrives, so a frame that arrives after a
 * later one (a B-frame after the reference frame it depends on) moves that
 * frame one presentation index up: near the recording tail a presentation
 * index names a frame only until the reorder window has closed. The stable
 * identities are the pts and the decode index. Code that keeps a frame
 * across calls keeps its pts (or its decode index), and code that needs a
 * frame plus its keyframe takes them with one `Locate` call (one lock).
 */
class Timeline {
 public:
  Timeline() = default;

  void Reserve(size_t n);
  /** Live path; thread-safe. Decode order = the order of the calls. */
  void Append(const SampleEntry& sample);
  void AssignImmutable(std::vector<SampleEntry> presentationOrdered);
  /**
   * Live: the stream's nominal frame interval, the bound of the last frame's
   * duration (`endUs`). 0 (the default): none.
   */
  void SetNominalFrameIntervalUs(int64_t us);

  int64_t frameCount() const;
  bool empty() const { return frameCount() == 0; }

  Status Get(int64_t presentationIndex, SampleEntry* out) const;
  /** Frame whose [pts_i, pts_{i+1}) contains t. Last frame if t == end. */
  int64_t SampleAtPts(int64_t tUs) const;
  /**
   * Range rule: first presentation index whose frame *midpoint*
   * (pts + duration / 2) is >= tUs; frameCount() when none is.
   * A time range [fromUs, toUs) holds exactly the frames
   * [FirstSampleAtOrAfterMid(fromUs), FirstSampleAtOrAfterMid(toUs)), so
   * adjacent ranges share every boundary without overlap or gap, and the
   * frame count is (toUs - fromUs) rounded to whole frames. Using the
   * midpoint keeps a boundary that is a microsecond off a frame start (pts
   * are rounded to whole microseconds) from adding or dropping a frame.
   * A frame's duration is the distance to the next pts; the last frame's is
   * the one `endUs()` uses.
   */
  int64_t FirstSampleAtOrAfterMid(int64_t tUs) const;
  /** Presentation index of the next (`dir>0`) or previous (`dir<0`) frame.
   *  Clamps to [0, n-1]. Sets *atEdge when the neighbor does not exist. */
  int64_t NeighborSample(int64_t tUs, int dir, bool* atEdge) const;
  /** The pts of the frame `NeighborSample` names, under one lock. False when empty. */
  bool NeighborPts(int64_t tUs, int dir, int64_t* ptsUs, bool* atEdge) const;
  int64_t KeyframeAtOrBefore(int64_t sampleIdx) const;
  int64_t ClosestKeyframe(int64_t tUs) const;
  std::vector<int64_t> KeyframeTimes(int64_t fromUs, int64_t toUs,
                                     size_t maxCount) const;
  int64_t startUs() const;
  /**
   * Where the latest frame ends: its pts plus the last frame's duration.
   * Offline: the step from the frame before it. Live: the shortest step
   * among the latest frames (the last 8 in presentation order), bounded by
   * the nominal frame interval, 33.333 ms without either. That is the live
   * edge: a frame interval after the latest frame, whatever the reorder or a
   * gap before it, and for a finished live buffer the one end of the buffer.
   */
  int64_t endUs() const;

  /** Decode-order index of presentation sample i. */
  int64_t DecodeIndexOf(int64_t presentationIndex) const;
  /** Presentation index of decode-order sample i. */
  int64_t PresentationOfDecode(int64_t decodeIndex) const;

  /** A frame and the keyframe a decode of it starts at, as of one moment. */
  struct Located {
    int64_t index = -1;  // presentation index
    int64_t ptsUs = 0;
    int64_t decodeIndex = -1;
    uint32_t flags = 0;
    int64_t keyIndex = -1;  // keyframe at or before it (presentation index)
    int64_t keyPtsUs = 0;
    int64_t keyDecodeIndex = -1;
  };
  enum class Pick {
    Covering,            // SampleAtPts
    Nearest,             // FirstSampleAtOrAfterMid, clamped to the last frame
    KeyframeAtOrBefore,  // the keyframe at or before the covering frame
    ClosestKeyframe,     // ClosestKeyframe
  };
  /** The frame `pick` finds for `tUs`, under one lock. False when empty. */
  bool Locate(int64_t tUs, Pick pick, Located* out) const;
  /** The frame at presentation index `i` now, under one lock. */
  bool LocateIndex(int64_t presentationIndex, Located* out) const;
  /**
   * The frame covering `tUs` (SampleAtPts) and its pts, under one lock,
   * without the keyframe lookup. False when empty.
   */
  bool CoveringFrame(int64_t tUs, int64_t* presentationIndex,
                     int64_t* ptsUs) const;

  uint64_t generation() const;

 private:
  int64_t CountLocked() const { return static_cast<int64_t>(samples_.size()); }
  /** The sample at presentation index `i` (0 <= i < count). */
  const SampleEntry& AtLocked(int64_t i) const;
  int64_t DecodeOfLocked(int64_t presentationIndex) const;
  int64_t CoveringLocked(int64_t tUs) const;
  int64_t FirstAtOrAfterMidLocked(int64_t tUs) const;
  int64_t NeighborLocked(int64_t tUs, int dir, bool* atEdge) const;
  int64_t KeyAtOrBeforeLocked(int64_t i) const;
  int64_t ClosestKeyLocked(int64_t tUs) const;
  /** The last frame's duration (see endUs). */
  int64_t LastFrameDurLocked() const;
  void FillLocked(int64_t i, Located* out) const;

  mutable std::mutex mu_;
  // Offline: presentation order. Live: arrival (decode) order.
  std::vector<SampleEntry> samples_;
  // Decode index <-> presentation index. Offline: from the dts (built once).
  // Live: the storage index is the decode index; kept as frames arrive.
  std::vector<int64_t> decodeToPres_;
  std::vector<int64_t> presToDecode_;
  int64_t nominalFrameUs_ = 0;
  uint64_t generation_ = 0;
  bool immutable_ = false;
};

}  // namespace video
}  // namespace sherpa_onnx
