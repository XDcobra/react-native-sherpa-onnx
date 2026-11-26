#pragma once

#include <cstdint>
#include <mutex>
#include <vector>

#include "VideoTypes.h"
#include "audio/AudioTimeline.h"

namespace sherpa_onnx {
namespace video {

class AudioPacketRing {
 public:
  void Configure(int64_t ringSeconds, int64_t ringMaxBytes);
  /** Appends; then drops the oldest packets past the byte cap, and those before
   *  the last ringSeconds but the pre-roll (as EvictBefore). */
  Status Append(const EncodedPacket& pkt, AudioTimeline* timeline);
  /** Drop the packets before keepStartUs (the video ring's start) but the one
   *  that holds it and one before that (the decode's pre-roll). */
  void EvictBefore(int64_t keepStartUs);
  Status Read(int64_t index, EncodedPacket* out) const;
  bool Contains(int64_t index) const;
  int64_t firstIndex() const;
  int64_t lastIndex() const;
  TimeRange rangeUs() const;
  void Clear();
  int64_t byteSize() const { return bytes_; }

 private:
  void DropBeforeLocked(int64_t keepStartUs);
  void DropFrontLocked();

  mutable std::mutex mu_;
  std::vector<EncodedPacket> packets_;
  int64_t firstIndex_ = 0;
  int64_t bytes_ = 0;
  int64_t ringSeconds_ = 10;
  int64_t ringMaxBytes_ = 8LL * 1024 * 1024;
};

}  // namespace video
}  // namespace sherpa_onnx
