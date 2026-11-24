#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "VideoTypes.h"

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

/**
 * Blends overlay images into NV12 frames before encoding.
 *
 * Frames must arrive in output order. An image is decoded and converted to the
 * frame's colour space once, when it first becomes visible, and dropped after
 * its `toUs`; only overlays visible at the current frame stay in memory.
 * Blending writes into a private copy of the frame: decoded frames are shared
 * with the decode cache and are never modified.
 */
class OverlayCompositor {
 public:
  OverlayCompositor();
  ~OverlayCompositor();
  OverlayCompositor(const OverlayCompositor&) = delete;
  OverlayCompositor& operator=(const OverlayCompositor&) = delete;

  /**
   * `frameWidth` / `frameHeight` are the encoded output size. Fails with
   * `VIDEO_INVALID_ARGUMENT` on a spec without a path, with `toUs <= fromUs`,
   * a rectangle outside `0..1`, or opacity outside `0..1`.
   */
  Status Init(std::vector<ExportOverlaySpec> specs, int frameWidth,
              int frameHeight, ColorMatrix matrix, ColorRange range);

  bool empty() const;

  /**
   * Blends every overlay visible at `outPtsUs` into a copy of `src`. Returns
   * false in `value` (and leaves `*out` untouched) when nothing is visible.
   * A file that cannot be decoded fails with `VIDEO_INVALID_ARGUMENT`.
   */
  Result<bool> Compose(int64_t outPtsUs, const Nv12View& src, Nv12View* out);

  /** Overlays decoded so far (tests). */
  int decodedCount() const;

 private:
  struct Prepared;
  Status Prepare(size_t index);

  std::vector<ExportOverlaySpec> specs_;
  /** Spec indices sorted by `fromUs`. */
  std::vector<size_t> order_;
  size_t nextToActivate_ = 0;
  std::vector<std::unique_ptr<Prepared>> active_;
  int frameW_ = 0;
  int frameH_ = 0;
  ColorMatrix matrix_ = ColorMatrix::Bt709;
  ColorRange range_ = ColorRange::Limited;
  std::vector<uint8_t> scratch_;
  int decoded_ = 0;
};

}  // namespace video
}  // namespace sherpa_onnx
