#include "peaks/PeaksStore.h"

#include <algorithm>

#include "core/Uuid.h"

namespace sherpa_onnx {
namespace video {
namespace peaks {

PeaksStore& PeaksStore::Instance() {
  static PeaksStore* store = new PeaksStore();
  return *store;
}

std::string PeaksStore::Put(std::shared_ptr<const PeaksData> data) {
  const std::string id = "pk_" + UuidV4();
  std::lock_guard<std::mutex> lock(mu_);
  items_[id] = std::move(data);
  return id;
}

std::shared_ptr<const PeaksData> PeaksStore::Get(const std::string& id) const {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = items_.find(id);
  return it == items_.end() ? nullptr : it->second;
}

bool PeaksStore::Release(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  return items_.erase(id) > 0;
}

size_t PeaksStore::TotalBytes() const {
  std::lock_guard<std::mutex> lock(mu_);
  size_t n = 0;
  for (const auto& kv : items_) n += kv.second->byteLength();
  return n;
}

size_t PeaksStore::Count() const {
  std::lock_guard<std::mutex> lock(mu_);
  return items_.size();
}

int64_t CopyPeaksInto(const PeaksData& d, int64_t fromBucket, int64_t bucketCount,
                      int64_t mergeBuckets, float* dest, size_t destFloats,
                      std::string* code, std::string* message) {
  auto fail = [&](const char* c, const char* m) -> int64_t {
    if (code) *code = c;
    if (message) *message = m;
    return -1;
  };
  const int64_t m = mergeBuckets < 1 ? 1 : mergeBuckets;
  const int64_t total = d.bucketCount();
  if (fromBucket < 0 || bucketCount < 0) {
    return fail(kErrPeaksInvalid, "peaks: fromBucket and bucketCount must be >= 0");
  }
  if (fromBucket >= total || bucketCount == 0) return 0;
  const int64_t stride = static_cast<int64_t>(d.channels) * 2;
  const int64_t groups = (total - fromBucket + m - 1) / m;
  const int64_t n = std::min(bucketCount, groups);
  if (static_cast<size_t>(n * stride) > destFloats) {
    return fail(kErrPeaksInvalid, "peaks: the destination is too small");
  }
  const float* src = d.data.data();
  if (m == 1) {
    std::copy(src + fromBucket * stride, src + (fromBucket + n) * stride, dest);
    return n;
  }
  for (int64_t j = 0; j < n; ++j) {
    const int64_t a = fromBucket + j * m;
    const int64_t b = std::min(a + m, total);
    float* o = dest + j * stride;
    std::copy(src + a * stride, src + (a + 1) * stride, o);
    for (int64_t k = a + 1; k < b; ++k) {
      const float* s = src + k * stride;
      for (int c = 0; c < d.channels; ++c) {
        o[c * 2] = std::min(o[c * 2], s[c * 2]);
        o[c * 2 + 1] = std::max(o[c * 2 + 1], s[c * 2 + 1]);
      }
    }
  }
  return n;
}

}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
