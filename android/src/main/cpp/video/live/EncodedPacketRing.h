#pragma once

#include <cstdint>
#include <mutex>
#include <vector>

#include "VideoTypes.h"
#include "core/Timeline.h"

namespace sherpa_onnx {
namespace video {

/**
 * The packets of a live buffer in the order they came (decode order, index
 * for index with the timeline's decode order). Eviction drops whole GOPs from
 * the front once what it holds spans more than the ring's seconds (from its
 * first frame to the latest one) or its bytes.
 */
class EncodedPacketRing {
 public:
  void Configure(int64_t ringSeconds, int64_t ringMaxBytes);

  /** Drops packets until the first keyframe (counted). */
  Status Append(const EncodedPacket& pkt, Timeline* timeline);

  /** By decode index (the timeline's decode order). */
  Status Read(int64_t decodeIndex, EncodedPacket* out) const;
  bool Contains(int64_t decodeIndex) const;
  int64_t firstIndex() const;
  int64_t lastIndex() const;
  int64_t byteSize() const;
  int64_t droppedBeforeKey() const { return droppedBeforeKey_; }
  int64_t evictedFrames() const { return evictedFrames_; }
  /** Presentation times of the first frame it holds (a keyframe) and the latest one. */
  TimeRange rangeUs() const;
  void Clear();
  /** Evict whole GOPs until newest GOP remains. */
  void TrimToNewestGop();

 private:
  void EvictLocked(int64_t keepSeconds, int64_t keepBytes);
  /** Removes the first `count` packets (whole GOPs). */
  void DropFrontLocked(size_t count);

  mutable std::mutex mu_;
  std::vector<EncodedPacket> packets_;  // decode order, index firstIndex_ first
  // The latest presentation time held (with B-frames not the last packet's).
  int64_t maxPtsUs_ = 0;
  int64_t firstIndex_ = 0;
  int64_t bytes_ = 0;
  int64_t ringSeconds_ = 10;
  int64_t ringMaxBytes_ = 32LL * 1024 * 1024;
  int64_t droppedBeforeKey_ = 0;
  int64_t evictedFrames_ = 0;
  bool seenKey_ = false;
};

}  // namespace video
}  // namespace sherpa_onnx
