#pragma once

#include "../OcrImageOps.h"

namespace sherpa_onnx::ocr::doctr {

using ::sherpa_onnx::ocr::AdjustRecImage;
using ::sherpa_onnx::ocr::ResizeRgb;
using ::sherpa_onnx::ocr::RgbImage;
using ::sherpa_onnx::ocr::WarpQuadRgb;

inline std::vector<float> SubtractMeanNormalizeRgb(const uint8_t* rgb, int w, int h,
                                              const float mean[3], const float stddev[3]) {
  return NormalizeRgb(rgb, w, h, mean, stddev, OcrChannelOrder::Rgb);
}

}  // namespace sherpa_onnx::ocr::doctr
