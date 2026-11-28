#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "peaks/PeaksAccumulator.h"

namespace sherpa_onnx {
namespace video {
namespace peaks {

enum class PeaksSourceKind { Buffer = 0, File = 1, Video = 2 };

struct PeaksRequest {
  PeaksSourceKind kind = PeaksSourceKind::File;
  /** An offline AudioBuffer id, a file path FFmpeg opens, or an offline video buffer id. */
  std::string ref;
  /** 1 (channels averaged) or 2 (left / right). */
  int channels = 1;
  /** Exactly one of `bucketUs` and `buckets`. */
  int64_t bucketUs = 0;
  /** At most this many buckets over the range (the bucket length is chosen). */
  int64_t buckets = 0;
  int64_t fromUs = 0;
  /** < 0: to the end. */
  int64_t toUs = -1;
  /** 0: kDefaultMaxBuckets. */
  int64_t maxBuckets = 0;
};

struct PeaksStats {
  int64_t computeMicros = 0;
  /** The accumulator's high-water mark (data it grew); the decoder's own buffers are extra. */
  size_t workingBytes = 0;
  int64_t decodedFrames = 0;
};

/**
 * Streams a file's PCM: calls `onInfo` once (sample rate, channels, a duration
 * estimate in µs or -1), then `onChunk` per interleaved block until the end;
 * `onChunk` returning false stops the decode. The platform installs the
 * FFmpeg implementation (`InstallPeaksFileDecoder`).
 */
using FileStreamFn = std::function<Status(
    const std::string& path, std::atomic<bool>* cancel,
    const std::function<Status(int sampleRate, int channels, int64_t durationUsEstimate)>& onInfo,
    const std::function<bool(const float* frames, int count)>& onChunk)>;

void SetFileStream(FileStreamFn fn);

/** Computes the peaks of `request` without keeping any decoded PCM. */
Result<std::shared_ptr<const PeaksData>> ComputePeaks(const PeaksRequest& request,
                                                      std::atomic<bool>* cancel,
                                                      PeaksStats* stats);

}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
