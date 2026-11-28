#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "VideoTypes.h"

// E3 overlays. Since G5 the GPU compositor draws them (SceneBuilder overlay
// draws, premultiplied, with their opacity); this file keeps the spec and the
// image loading. The CPU blend in NV12 is gone with the CPU export path.

namespace sherpa_onnx {
namespace video {

/**
 * An image drawn over the exported picture for `[fromUs, toUs)` of the output
 * timeline. The rectangle is given as fractions of the output frame
 * (`0..1`); the image is scaled into it. Images keep their alpha channel.
 */
struct ExportOverlaySpec {
  /** PNG / JPEG / BMP / TGA file (alpha from PNG / TGA). */
  std::string imagePath;
  int64_t fromUs = 0;
  int64_t toUs = 0;
  double x = 0;
  double y = 0;
  double w = 1;
  double h = 1;
  /** Multiplies the image alpha, `0..1`. */
  double opacity = 1;
};

/** An overlay's image, decoded for the compositor: RGBA8, premultiplied by its alpha. */
struct OverlayImage {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgba;
};

/**
 * Decodes overlay `index`'s image file (PNG / JPEG / BMP / TGA) and
 * premultiplies it. An image more than twice as large as the box it is drawn
 * into on an `outW` x `outH` frame is box-filtered down to that box first, so
 * the compositor's bilinear draw does not alias it. The spec's opacity is not
 * applied here: the draw carries it. Fails with `VIDEO_INVALID_ARGUMENT` when
 * the file cannot be decoded.
 */
Status LoadOverlayImage(const ExportOverlaySpec& spec, size_t index, int outW, int outH,
                        OverlayImage* out);

}  // namespace video
}  // namespace sherpa_onnx
