#pragma once

#include <string>
#include <vector>

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The canvas and the per-piece looks as JS sends them (the `framing` and
 * `canvasColor` options of `exportVideo`, `exportVideoFrame`,
 * `renderVideoThumbnails`, `getExportOutputSize` and the preview): `numbers`
 * is a flat array `[width, height, background (0 none: black, 1 blur, 2
 * colour), blurRadius]` followed by `[fit (0 unset, 1 fill, 2 fit), x, y,
 * zoom, hasCrop]` for each plan piece (blank pieces carry zeros); an empty
 * array is no framing at all. `canvasColor` is `canvas.background.color` as
 * the caller wrote it, read by `ParseColorString` for background 2.
 */
struct FramingWire {
  std::vector<double> numbers;
  std::string canvasColor;
  bool empty() const { return numbers.empty(); }
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
