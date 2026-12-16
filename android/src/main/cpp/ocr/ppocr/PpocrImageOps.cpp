#include "PpocrImageOps.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace sherpa_onnx::ocr::ppocr {

ScaleParam MakeDetScale(int src_w, int src_h, int max_side_len) {
  if (src_w <= 0 || src_h <= 0) {
    throw std::invalid_argument("MakeDetScale: invalid source size");
  }
  float ratio = 1.f;
  const int long_side = std::max(src_w, src_h);
  if (long_side > max_side_len) {
    ratio = static_cast<float>(max_side_len) / static_cast<float>(long_side);
  }
  int dst_w = std::max(32, static_cast<int>(std::round(src_w * ratio)));
  int dst_h = std::max(32, static_cast<int>(std::round(src_h * ratio)));
  dst_w = (dst_w / 32) * 32;
  dst_h = (dst_h / 32) * 32;
  dst_w = std::max(dst_w, 32);
  dst_h = std::max(dst_h, 32);
  ScaleParam s;
  s.src_w = src_w;
  s.src_h = src_h;
  s.dst_w = dst_w;
  s.dst_h = dst_h;
  s.ratio_w = static_cast<float>(dst_w) / static_cast<float>(src_w);
  s.ratio_h = static_cast<float>(dst_h) / static_cast<float>(src_h);
  return s;
}

}  // namespace sherpa_onnx::ocr::ppocr
