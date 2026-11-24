#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

#include "VideoTypes.h"
#include "mix/MixPlan.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

/** Range of `Clip::speed`. */
inline constexpr double kMinSpeed = 0.25;
inline constexpr double kMaxSpeed = 4.0;

/** Output frames for `frames` input frames at `speed`: `llround(frames / speed)`. */
inline int64_t StretchedFrames(int64_t frames, double speed) {
  return static_cast<int64_t>(std::llround(static_cast<double>(frames) / speed));
}

/**
 * Receives the output in order, in blocks of interleaved frames; returns
 * false when it cannot take them (the stretch stops with `kErrSpoolIo`).
 * The blocks add up to `StretchedFrames(frames, speed)` frames, so a long
 * clip never has to exist in memory twice.
 */
using StretchSink = std::function<bool(const float* interleaved, int64_t frames)>;

/**
 * Plays `frames` interleaved input frames `speed` times as fast, at the same
 * rate, into `out` (`StretchedFrames(frames, speed)` frames). Frame `j` of
 * the output is the source around frame `j · speed`: the stretcher's latency
 * is compensated, so edges stay where the timeline puts them.
 *
 * `keepPitch`: signalsmith-stretch (the pitch stays); otherwise the band-
 * limited resampler (pitch and speed change together). `cancel` is checked
 * between blocks (`kErrCancelled`).
 */
Status StretchPcm(const float* in, int64_t frames, int channels, int rate,
                  double speed, bool keepPitch, const StretchSink& sink,
                  std::atomic<bool>* cancel);

/** The same into a vector. */
Status StretchPcm(const float* in, int64_t frames, int channels, int rate,
                  double speed, bool keepPitch, std::vector<float>* out,
                  std::atomic<bool>* cancel);

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
