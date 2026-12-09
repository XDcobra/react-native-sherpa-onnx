#include "peaks/PeaksAccumulator.h"

#include <algorithm>
#include <limits>

namespace sherpa_onnx {
namespace video {
namespace peaks {

int64_t BucketStartFrame(int64_t index, int64_t bucketUs, int sampleRate) {
  // floor(index * bucketUs * rate / 1e6) via q = bucketUs * rate, then
  // index*(q/1e6) + (index*(q%1e6))/1e6, without __int128 (not available on armv7).
  const int64_t q = bucketUs * static_cast<int64_t>(sampleRate);
  return index * (q / 1000000) + (index * (q % 1000000)) / 1000000;
}

Status PeaksAccumulator::Init(const PeaksOptions& options) {
  o_ = options;
  if (o_.sampleRate <= 0 || o_.srcChannels < 1 ||
      (o_.outChannels != 1 && o_.outChannels != 2)) {
    return Status::Fail(kErrPeaksInvalid, "peaks: sample rate or channels");
  }
  if (o_.bucketUs <= 0 ||
      (o_.bucketUs < 1000000 &&
       o_.bucketUs * static_cast<int64_t>(o_.sampleRate) < 1000000)) {
    return Status::Fail(
        kErrPeaksInvalid,
        "peaks: a bucket must hold at least one frame (bucketUs * rate >= 1e6)");
  }
  if (o_.bucketUs > std::numeric_limits<int64_t>::max() / o_.sampleRate) {
    return Status::Fail(kErrPeaksInvalid, "peaks: bucket length too large");
  }
  maxBuckets_ = o_.maxBuckets > 0 ? o_.maxBuckets : kDefaultMaxBuckets;
  bucketUs_ = o_.bucketUs;
  stride_ = o_.outChannels * 2;
  skipLeft_ = std::max<int64_t>(o_.skipFrames, 0);
  d_ = PeaksData{};
  d_.channels = o_.outChannels;
  d_.sampleRate = o_.sampleRate;
  const int64_t hint = std::min(std::max<int64_t>(o_.expectedBuckets, 0), maxBuckets_);
  d_.data.reserve(static_cast<size_t>(hint) * static_cast<size_t>(stride_));
  index_ = -1;
  next_ = 0;
  taken_ = 0;
  done_ = o_.maxFrames == 0;
  ready_ = true;
  return Status::Ok();
}

// Pairs of buckets become one (the bucket length doubles). The boundaries of
// the doubled rule are every other old boundary, so this is exact. `index_` is
// the last (open) bucket; the merged bucket that holds it stays open.
void PeaksAccumulator::Merge() {
  const int64_t n = index_ + 1;
  float* v = d_.data.data();
  const int ch = d_.channels;
  const int64_t out = (n + 1) / 2;
  for (int64_t j = 0; j < out; ++j) {
    const int64_t a = 2 * j;
    const int64_t b = a + 1;
    float* dst = v + j * stride_;
    if (a != j) std::copy(v + a * stride_, v + a * stride_ + stride_, dst);
    if (b < n) {
      const float* s = v + b * stride_;
      for (int c = 0; c < ch; ++c) {
        dst[c * 2] = std::min(dst[c * 2], s[c * 2]);
        dst[c * 2 + 1] = std::max(dst[c * 2 + 1], s[c * 2 + 1]);
      }
    }
  }
  d_.data.resize(static_cast<size_t>(out) * static_cast<size_t>(stride_));
  bucketUs_ *= 2;
  index_ /= 2;
  next_ = BucketStartFrame(index_ + 1, bucketUs_, o_.sampleRate);
}

Status PeaksAccumulator::OpenBucket() {
  for (;;) {
    const int64_t idx = index_ + 1;
    if (idx < maxBuckets_) {
      index_ = idx;
      next_ = BucketStartFrame(idx + 1, bucketUs_, o_.sampleRate);
      constexpr float kInf = std::numeric_limits<float>::infinity();
      for (int c = 0; c < d_.channels; ++c) {
        d_.data.push_back(kInf);
        d_.data.push_back(-kInf);
      }
      return Status::Ok();
    }
    if (!o_.fitToMaxBuckets) {
      return Status::Fail(kErrPeaksTooLarge,
                          "peaks: more than " + std::to_string(maxBuckets_) +
                              " buckets; use a longer bucketUs or a smaller range");
    }
    Merge();
    // The merged last bucket may still take the next frame.
    if (taken_ < next_) return Status::Ok();
  }
}

Status PeaksAccumulator::Feed(const float* in, int64_t frames) {
  if (!ready_) return Status::Fail(kErrPeaksInvalid, "peaks: not initialised");
  const int src = o_.srcChannels;
  const int outCh = o_.outChannels;
  const float srcCount = static_cast<float>(src);
  while (frames > 0 && !done_) {
    if (skipLeft_ > 0) {
      const int64_t s = std::min(skipLeft_, frames);
      skipLeft_ -= s;
      in += s * src;
      frames -= s;
      continue;
    }
    if (index_ < 0 || taken_ >= next_) {
      auto st = OpenBucket();
      if (!st.ok) return st;
    }
    int64_t run = std::min(frames, next_ - taken_);
    if (o_.maxFrames >= 0) run = std::min(run, o_.maxFrames - taken_);
    float* b = d_.data.data() + static_cast<size_t>(index_) * static_cast<size_t>(stride_);
    if (outCh == 1) {
      float lo = b[0];
      float hi = b[1];
      if (src == 1) {
        for (int64_t i = 0; i < run; ++i) {
          const float x = in[i];
          lo = std::min(lo, x);
          hi = std::max(hi, x);
        }
      } else if (src == 2) {
        for (int64_t i = 0; i < run; ++i) {
          const float x = (in[2 * i] + in[2 * i + 1]) * 0.5f;
          lo = std::min(lo, x);
          hi = std::max(hi, x);
        }
      } else {
        for (int64_t i = 0; i < run; ++i) {
          float acc = 0.f;
          const float* f = in + i * src;
          for (int c = 0; c < src; ++c) acc += f[c];
          const float x = acc / srcCount;
          lo = std::min(lo, x);
          hi = std::max(hi, x);
        }
      }
      b[0] = lo;
      b[1] = hi;
    } else {
      float lo0 = b[0], hi0 = b[1], lo1 = b[2], hi1 = b[3];
      const int second = src > 1 ? 1 : 0;
      for (int64_t i = 0; i < run; ++i) {
        const float* f = in + i * src;
        const float l = f[0];
        const float r = f[second];
        lo0 = std::min(lo0, l);
        hi0 = std::max(hi0, l);
        lo1 = std::min(lo1, r);
        hi1 = std::max(hi1, r);
      }
      b[0] = lo0;
      b[1] = hi0;
      b[2] = lo1;
      b[3] = hi1;
    }
    taken_ += run;
    in += run * src;
    frames -= run;
    if (o_.maxFrames >= 0 && taken_ >= o_.maxFrames) done_ = true;
  }
  return Status::Ok();
}

PeaksData PeaksAccumulator::Finish() {
  d_.bucketUs = bucketUs_;
  d_.frames = taken_;
  d_.data.shrink_to_fit();
  ready_ = false;
  return std::move(d_);
}

size_t PeaksAccumulator::workingBytes() const {
  return d_.data.capacity() * sizeof(float) + sizeof(*this);
}

}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
