#pragma once

#include <cstdint>
#include <vector>

namespace sherpa_onnx {
namespace ocr {

struct RgbImage {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgb;  // RGB8
};

/** Bilinear resize of RGB8. */
RgbImage ResizeRgb(const uint8_t* rgb, int w, int h, int dst_w, int dst_h);

enum class OcrChannelOrder { Rgb, Bgr };

/** NCHW float tensor: (pixel / 255 - mean) / std in the requested channel order. */
std::vector<float> NormalizeRgb(const uint8_t* rgb, int w, int h, const float mean[3],
                                const float stddev[3], OcrChannelOrder order);

/** Perspective crop of RGB quad (8 floats x0..y3) → RGB crop of size out_w x out_h. */
RgbImage WarpQuadRgb(
    const uint8_t* rgb,
    int src_w,
    int src_h,
    const float quad[8],
    int out_w,
    int out_h);

/** Resize to dst_h, then pad or crop to dst_w. Padding is white. */
RgbImage AdjustRecImage(const RgbImage& src, int dst_h, int dst_w);

}  // namespace ocr
}  // namespace sherpa_onnx
