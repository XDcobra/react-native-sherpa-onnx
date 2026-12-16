#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>

// An integer phase keeps each prefix at llround(inputFrames * outputRate / inputRate).
// The interpolator uses the two samples available when each output frame becomes due.
class PaLiveResampler {
 public:
  static size_t MaxOutputCount(size_t count, int inputRate, int outputRate) {
    constexpr auto max = std::numeric_limits<int>::max();
    const auto maxInput = uint64_t{max} * inputRate / outputRate;
    if (count > maxInput) throw std::runtime_error("Resampled live append is too large");
    return static_cast<size_t>((uint64_t{count} * outputRate + inputRate - 1) / inputRate);
  }

  size_t outputCount(size_t count, int inputRate, int outputRate) const {
    return static_cast<size_t>((uint64_t{count} * outputRate + remainder(inputRate)) / inputRate);
  }

  template <typename Sample>
  void convert(const Sample *input, size_t count, int inputRate, int outputRate,
               float *output, size_t outputCount) {
    if (count == 0) return;
    const int64_t carried = remainder(inputRate);
    // The next output becomes due at t = (emitted + 0.5) * inputRate/outputRate.
    // Read at t - 1 on the input grid so the right-hand sample is already available.
    const double ratio = static_cast<double>(inputRate) / outputRate;
    const double first = (2 * (inputRate / 2 - carried) + inputRate) / (2.0 * outputRate);
    const auto positionAt = [first, ratio](size_t i) { return first + i * ratio; };
    const float firstSample = asFloat(input[0]);
    const float previous = inputRate_ == inputRate ? lastSample_ : firstSample;
    size_t begin = 0;
    while (begin < outputCount && positionAt(begin) < 1.0) {
      output[begin] = previous + (firstSample - previous) * static_cast<float>(positionAt(begin));
      ++begin;
    }
    size_t end = outputCount;
    while (end > begin && positionAt(end - 1) >= static_cast<double>(count)) --end;
    // The interior positions increase from at least 1 to below count. Handle the
    // boundaries outside the loop to keep sample indexing there within the input.
    for (size_t i = begin; i < end; ++i) {
      const double position = positionAt(i);
      const auto index = static_cast<size_t>(position);
      const float left = asFloat(input[index - 1]);
      const float next = asFloat(input[index]);
      output[i] = left + (next - left) * static_cast<float>(position - index);
    }
    remainder_ = (uint64_t{count} * outputRate + carried) % inputRate;
    inputRate_ = inputRate;
    lastSample_ = asFloat(input[count - 1]);
    if (end < outputCount) std::fill(output + end, output + outputCount, lastSample_);
  }

  void reset() {
    if (inputRate_ != 0) inputRate_ = 0;
  }

 private:
  int64_t remainder(int inputRate) const {
    return inputRate_ == inputRate ? remainder_ : inputRate / 2;
  }

  static float asFloat(float sample) { return sample; }
  static float asFloat(int16_t sample) { return sample * (1.0f / 32768.0f); }

  int inputRate_ = 0;
  int64_t remainder_ = 0;
  float lastSample_ = 0;
};
