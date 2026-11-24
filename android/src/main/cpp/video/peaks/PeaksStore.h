#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "peaks/PeaksAccumulator.h"

namespace sherpa_onnx {
namespace video {
namespace peaks {

/**
 * The computed peaks, kept native: JS holds an id and copies slices into its
 * own arrays (`CopyPeaksInto`, behind the JSI `copyAudioPeaksInto`).
 */
class PeaksStore {
 public:
  static PeaksStore& Instance();

  std::string Put(std::shared_ptr<const PeaksData> data);
  std::shared_ptr<const PeaksData> Get(const std::string& id) const;
  bool Release(const std::string& id);
  /** Bytes of every result still held. */
  size_t TotalBytes() const;
  size_t Count() const;

 private:
  mutable std::mutex mu_;
  std::map<std::string, std::shared_ptr<const PeaksData>> items_;
};

/**
 * Copies `bucketCount` buckets starting at `fromBucket` into `dest`
 * (`channels * 2` floats per bucket: min, max per channel). With
 * `mergeBuckets` m > 1 every output bucket is the min / max of m source
 * buckets (a coarser zoom level, the last group may be shorter). Writes at
 * most `destFloats` floats. Returns the buckets written, or -1 with `code`
 * set.
 */
int64_t CopyPeaksInto(const PeaksData& data, int64_t fromBucket, int64_t bucketCount,
                      int64_t mergeBuckets, float* dest, size_t destFloats,
                      std::string* code, std::string* message);

}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
