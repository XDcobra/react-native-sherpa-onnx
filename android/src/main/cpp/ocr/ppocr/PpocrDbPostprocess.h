#pragma once

#include "../OcrDetPostprocess.h"
#include "PpocrImageOps.h"

namespace sherpa_onnx::ocr::ppocr {

using ::sherpa_onnx::ocr::DetBox;
using ::sherpa_onnx::ocr::SortDetBoxesReadingOrder;

/** Convert the model's probabilities to source image boxes. */
inline std::vector<DetBox> DbPostprocess(
    const float* pred, int pred_h, int pred_w, const ScaleParam& scale,
    float box_thresh, float box_score_thresh, float unclip_ratio) {
  const OcrDetScale mapping{scale.src_w, scale.src_h, scale.ratio_w, scale.ratio_h, true};
  return OcrDetPostprocess(pred, pred_h, pred_w, mapping, false,
                           box_thresh, box_score_thresh, unclip_ratio);
}

}  // namespace sherpa_onnx::ocr::ppocr
