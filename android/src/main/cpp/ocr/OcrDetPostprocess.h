#pragma once

#include <vector>

namespace sherpa_onnx::ocr {

struct DetBox {
  float quad[8] = {};  // tl,tr,br,bl in source image coords
  float score = 0.f;
};

struct OcrDetScale {
  int src_w = 0;
  int src_h = 0;
  float ratio_w = 1.f;
  float ratio_h = 1.f;
  bool divide = false;
};

/** Threshold, dilate, label, and expand boxes from a row-major DB prediction map. */
std::vector<DetBox> OcrDetPostprocess(
    const float* pred, int pred_h, int pred_w, const OcrDetScale& scale,
    bool applySigmoid, float box_thresh, float box_score_thresh, float unclip_ratio);

/** Sort boxes top-to-bottom, then left-to-right. */
void SortDetBoxesReadingOrder(std::vector<DetBox>& boxes);

}  // namespace sherpa_onnx::ocr
