#pragma once

#include "VideoTypes.h"
#include "core/AlignedBuffer.h"

namespace sherpa_onnx {
namespace video {

/** libyuv is the only conversion path. */
class ColorConvert {
 public:
  static const char* MatrixName(ColorMatrix m);
  static Status Nv12ToRgb24(const Nv12View& src, PackedPlane* dst,
                            ColorMatrix matrix, ColorRange range, bool packed);

  /** Gray8 is the Y plane (copy / rotate / scale). */
  static Status Nv12ToGray8(const Nv12View& src, PackedPlane* dst,
                            const VideoTransform& transform, int maxSide,
                            bool packed);

  /**
   * Re-expresses NV12 pixels of range `from` in range `to` (Y 16..235 and
   * UV 16..240 against 0..255, rounded). Equal ranges copy. `dst` must have
   * the size of `src`; it may not overlap `src`.
   */
  static void ConvertNv12Range(const Nv12View& src, ColorRange from,
                               ColorRange to, MutableNv12* dst);

  static Status ScaleNv12(const Nv12View& src, MutableNv12* dst);

  static Status RotateNv12(const Nv12View& src, MutableNv12* dst,
                           const VideoTransform& transform);

  /**
   * Convert NV12 → requested format, applying transform then optional maxSide
   * (longest edge). packed=true forces stride == width * bpp.
   * `encoding` is the matrix and range of `src` (used for RGB output only).
   */
  static Status Convert(const Nv12View& src, const YuvEncoding& encoding,
                        VideoPixelFormat format,
                        const VideoTransform& transform, int maxSide,
                        bool packed, AlignedBuffer* storage,
                        VideoFrameView* out);
};

}  // namespace video
}  // namespace sherpa_onnx
