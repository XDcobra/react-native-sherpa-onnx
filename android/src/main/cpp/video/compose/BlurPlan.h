#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The blur background's passes (E23), shared by the renderer and the CPU
 * reference. A blur of `sigma` canvas pixels (Gaussian standard deviation) is
 * run on a downsampled copy, so its cost does not grow with the radius:
 *
 *  1. the picture, covering the canvas, is drawn into a target of half the
 *     canvas size (the draw's colour stage already converted it to the output);
 *  2. that is halved again (a bilinear copy, which averages 2 x 2) until the
 *     sigma is at most `kTargetSigma` taps; at least one halving, so the
 *     first copy is always half size;
 *  3. a horizontal, then a vertical Gaussian pass of at most `kMaxTaps` taps
 *     on each side (`blur.frag` has 32);
 *  4. the result is drawn over the whole canvas, filtered bilinearly.
 */
struct BlurPlan {
  /** Sizes of the targets, from half the canvas down to the blurred size. */
  std::vector<int> widths;
  std::vector<int> heights;
  /** Gaussian sigma in the blurred size's pixels, per axis. */
  double sigmaX = 0;
  double sigmaY = 0;
  /** Taps on each side of the centre. */
  int tapsX = 0;
  int tapsY = 0;
};

inline constexpr double kBlurTargetSigma = 4.0;
inline constexpr int kBlurMaxTaps = 32;
/** Enough halvings for a sigma of 0.25 of a 16384 px canvas (4096 px) to reach `kBlurTargetSigma`. */
inline constexpr int kBlurMaxLevels = 10;

inline BlurPlan PlanBlur(int canvasWidth, int canvasHeight, double sigma) {
  BlurPlan p;
  int levels = 1;
  while (levels < kBlurMaxLevels && sigma / static_cast<double>(1 << levels) > kBlurTargetSigma) {
    ++levels;
  }
  int w = std::max(1, (canvasWidth + 1) / 2);
  int h = std::max(1, (canvasHeight + 1) / 2);
  p.widths.push_back(w);
  p.heights.push_back(h);
  for (int i = 1; i < levels; ++i) {
    w = std::max(1, (w + 1) / 2);
    h = std::max(1, (h + 1) / 2);
    p.widths.push_back(w);
    p.heights.push_back(h);
  }
  // Equal in canvas pixels: the target is smaller by w / canvasWidth.
  p.sigmaX = sigma * static_cast<double>(w) / canvasWidth;
  p.sigmaY = sigma * static_cast<double>(h) / canvasHeight;
  p.tapsX = std::clamp(static_cast<int>(std::ceil(3.0 * p.sigmaX)), 1, kBlurMaxTaps);
  p.tapsY = std::clamp(static_cast<int>(std::ceil(3.0 * p.sigmaY)), 1, kBlurMaxTaps);
  return p;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
