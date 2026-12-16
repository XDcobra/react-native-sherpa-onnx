#pragma once

#include "../OcrDetPostprocess.h"

namespace sherpa_onnx::ocr::doctr {

using ::sherpa_onnx::ocr::DetBox;
using ::sherpa_onnx::ocr::SortDetBoxesReadingOrder;

/** Convert the model's logits to source image boxes. */
inline std::vector<DetBox> DoctrDbPostprocess(
    const float* pred, int pred_h, int pred_w, int src_w, int src_h,
    float box_thresh, float box_score_thresh, float unclip_ratio) {
  if (pred_h <= 0 || pred_w <= 0) return {};
  const OcrDetScale mapping{src_w, src_h, static_cast<float>(src_w) / pred_w,
                            static_cast<float>(src_h) / pred_h, false};
  return OcrDetPostprocess(pred, pred_h, pred_w, mapping, true,
                           box_thresh, box_score_thresh, unclip_ratio);
}

}  // namespace sherpa_onnx::ocr::doctr
