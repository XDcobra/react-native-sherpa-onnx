#pragma once

#include <vector>

namespace sherpa_onnx::ocr {

struct DetBox {
  float quad[8] = {};  // tl,tr,br,bl in source image coords
  float score = 0.f;
};

struct OcrDetScale {
  int src_w;
  int src_h;
  float ratio_w;
  float ratio_h;
  bool divide;
};

/** Threshold, dilate, label, and expand boxes from a row-major DB prediction map. */
std::vector<DetBox> OcrDetPostprocess(
    const float* pred, int pred_h, int pred_w, const OcrDetScale& scale,
    bool applySigmoid, float box_thresh, float box_score_thresh, float unclip_ratio);

/** Sort boxes top-to-bottom, then left-to-right. */
void SortDetBoxesReadingOrder(std::vector<DetBox>& boxes);

}  // namespace sherpa_onnx::ocr
