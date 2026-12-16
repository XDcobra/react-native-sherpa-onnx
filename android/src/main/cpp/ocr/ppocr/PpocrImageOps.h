#pragma once

#include "../OcrImageOps.h"

namespace sherpa_onnx::ocr::ppocr {

using ::sherpa_onnx::ocr::AdjustRecImage;
using ::sherpa_onnx::ocr::ResizeRgb;
using ::sherpa_onnx::ocr::RgbImage;
using ::sherpa_onnx::ocr::WarpQuadRgb;

struct ScaleParam {
  int src_w = 0;
  int src_h = 0;
  int dst_w = 0;
  int dst_h = 0;
  float ratio_w = 1.f;
  float ratio_h = 1.f;
};

ScaleParam MakeDetScale(int src_w, int src_h, int max_side_len);

inline std::vector<float> SubtractMeanNormalize(const uint8_t* rgb, int w, int h,
                                              const float mean[3], const float stddev[3]) {
  return NormalizeRgb(rgb, w, h, mean, stddev, OcrChannelOrder::Bgr);
}

}  // namespace sherpa_onnx::ocr::ppocr
