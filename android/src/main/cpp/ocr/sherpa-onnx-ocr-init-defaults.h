/**
 * sherpa-onnx-ocr-init-defaults.h
 *
 * The single source of the OCR init defaults. The option rows (kOcrInitRows in
 * sherpa-onnx-ocr-init.h), OcrLoadOptions and the Load safety net take their defaults from here;
 * the bridges (Kotlin, ObjC++) hold no literal. The TS docs (ocr/types.ts, docs/ocr-offline.md)
 * state the same values; a jest guard compares them with this file. Header-only.
 */

#ifndef SHERPA_ONNX_OCR_INIT_DEFAULTS_H
#define SHERPA_ONNX_OCR_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct OcrInitDefaults {
  static constexpr int32_t kNumThreads = 4;
  /** Longest side for the detector resize (PP-OCR style). */
  static constexpr int32_t kMaxSideLen = 960;
  static constexpr bool kEnableOrientationClassifier = true;
  /** A negative threshold: the family default applies. */
  static constexpr float kDetBoxThresh = -1.f;
  static constexpr float kDetBoxScoreThresh = -1.f;
  static constexpr float kDetUnclipRatio = 1.5f;
  /** VLM generation cap; 0 = the family default (8192). */
  static constexpr int32_t kMaxNewTokens = 0;
  /** paddleocr_vl smart_resize area cap; 0 = the family default (1003520). */
  static constexpr int32_t kMaxPixels = 0;
  static constexpr const char* kProvider = "cpu";
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_OCR_INIT_DEFAULTS_H
