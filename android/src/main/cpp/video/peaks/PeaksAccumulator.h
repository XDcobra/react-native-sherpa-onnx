#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace peaks {

inline const char* kErrPeaksInvalid = "AUDIO_PEAKS_INVALID_ARGUMENT";
inline const char* kErrPeaksSource = "AUDIO_PEAKS_SOURCE_FAILED";
inline const char* kErrPeaksTooLarge = "AUDIO_PEAKS_TOO_LARGE";
inline const char* kErrPeaksNotFound = "AUDIO_PEAKS_NOT_FOUND";
inline const char* kErrPeaksCancelled = "AUDIO_PEAKS_CANCELLED";

/** Buckets a result may hold unless the caller asks for fewer (32 MiB mono). */
inline constexpr int64_t kDefaultMaxBuckets = int64_t{1} << 22;

/**
 * The bucket rule, in integer frames: bucket `i` holds the frames
 * `[floor(i * bucketUs * rate / 1e6), floor((i + 1) * bucketUs * rate / 1e6))`
 * counted from the first frame the accumulator takes (the range start). The
 * last bucket may be shorter. Doubling `bucketUs` keeps every other boundary,
 * which is why neighbouring buckets can be merged exactly.
 */
int64_t BucketStartFrame(int64_t index, int64_t bucketUs, int sampleRate);

/** Peaks of one source: `[min, max]` per output channel, bucket after bucket. */
struct PeaksData {
  int channels = 1;
  int sampleRate = 0;
  /** The bucket length in µs the data ended up with (`buckets` mode may double it). */
  int64_t bucketUs = 0;
  /** Source time of frame 0 (µs). */
  int64_t startUs = 0;
  /** Frames the peaks cover. */
  int64_t frames = 0;
  /** `bucketCount * channels * 2` floats. */
  std::vector<float> data;

  int64_t bucketCount() const {
    return channels > 0 ? static_cast<int64_t>(data.size()) / (channels * 2) : 0;
  }
  int64_t durationUs() const {
    return sampleRate > 0 ? frames * 1000000LL / sampleRate : 0;
  }
  size_t byteLength() const { return data.size() * sizeof(float); }
};

struct PeaksOptions {
  int sampleRate = 0;
  /** Channels of the interleaved frames fed in (>= 1). */
  int srcChannels = 1;
  /** 1: the channels averaged. 2: left and right (a mono source repeats). */
  int outChannels = 1;
  int64_t bucketUs = 0;
  /** 0: kDefaultMaxBuckets. */
  int64_t maxBuckets = 0;
  /**
   * At `maxBuckets` merge neighbouring buckets (the bucket length doubles)
   * instead of failing with `kErrPeaksTooLarge`.
   */
  bool fitToMaxBuckets = false;
  /** Frames dropped before the first bucket. */
  int64_t skipFrames = 0;
  /** Frames taken after the skipped ones (< 0: all). */
  int64_t maxFrames = -1;
  /** Buckets expected (a reserve hint only). */
  int64_t expectedBuckets = 0;
};

/**
 * Streaming min / max per bucket. Memory is the result itself: the samples are
 * never kept, so a ten-hour file costs what its bucket count costs.
 */
class PeaksAccumulator {
 public:
  Status Init(const PeaksOptions& options);
  /** Feeds `frames` interleaved frames. */
  Status Feed(const float* interleaved, int64_t frames);
  /** True once `maxFrames` have been taken (feeding more is a no-op). */
  bool Done() const { return done_; }
  /** Closes the last bucket and hands the data over. */
  PeaksData Finish();
  /** Bytes the accumulator holds now (the data it grew plus itself). */
  size_t workingBytes() const;
  int64_t framesTaken() const { return taken_; }

 private:
  void Merge();
  Status OpenBucket();

  PeaksOptions o_;
  int stride_ = 2;
  PeaksData d_;
  int64_t index_ = -1;
  int64_t next_ = 0;
  int64_t skipLeft_ = 0;
  int64_t taken_ = 0;
  int64_t maxBuckets_ = 0;
  int64_t bucketUs_ = 0;
  bool done_ = false;
  bool ready_ = false;
};

}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
