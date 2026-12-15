/**
 * sherpa-onnx-ocr-init.h
 *
 * The one OCR init path of both platforms. ResolveOcrInit turns the options the caller sent (an
 * OptionMap, see common/init/SoInitRequest.h) into the complete engine config before anything is
 * released: the envelope, the option rows (kOcrInitRows), the model family (the model kind table),
 * the custom path validation or the model detection of an auto init (the quantization included).
 * Every failure is a SoInitError; kOcrCodes turns it into the public code. The bridges only
 * convert, call the registry (common/init/SoEngineRegistry.h) and reject with the code row.
 */

#ifndef SHERPA_ONNX_OCR_INIT_H
#define SHERPA_ONNX_OCR_INIT_H

#include "OcrEngineConfig.h"
#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-ocr-init-defaults.h"

namespace sherpaonnx {

/** The OCR codes of each SoInitErrorKind (common/init/SoInitError.h). */
inline constexpr SoModuleCodes kOcrCodes{
    "OCR_INVALID_ARGUMENT", "OCR_INIT_FAILED",   "OCR_OUT_OF_MEMORY",
    "OCR_PROVIDER_FAILED",  "OCR_INSTANCE_BUSY", "OCR_INSTANCE_NOT_FOUND",
    "OCR_DESTROY_FAILED",
};

using OcrNoContext = int;
using OcrInitRows = SoInitRows<sherpa_onnx::ocr::OcrEngineConfig, OcrNoContext>;

/**
 * The OCR options (public TS names = bridge keys): a new option is one row here. Rules per kind in
 * common/init/SoInitOptionTable.h: numThreads and maxSideLen below 1 take the default; the
 * detector thresholds are passed as given (a negative one means the family default);
 * maxNewTokens and maxPixels are whole numbers >= 0 (0 = the family default); blank text takes the
 * default.
 */
inline constexpr OcrInitRows::Row kOcrInitRows[] = {
    OcrInitRows::NumThreads(&sherpa_onnx::ocr::OcrLoadOptions::num_threads, OcrInitDefaults::kNumThreads),
    OcrInitRows::Provider(&sherpa_onnx::ocr::OcrLoadOptions::provider, OcrInitDefaults::kProvider),
    OcrInitRows::Count("maxSideLen", &sherpa_onnx::ocr::OcrLoadOptions::max_side_len, 1, OcrInitDefaults::kMaxSideLen),
    OcrInitRows::Bool("enableOrientationClassifier", &sherpa_onnx::ocr::OcrLoadOptions::use_orientation_cls,
                      OcrInitDefaults::kEnableOrientationClassifier),
    OcrInitRows::Float("detBoxThresh", &sherpa_onnx::ocr::OcrLoadOptions::det_box_thresh,
                       OcrInitDefaults::kDetBoxThresh),
    OcrInitRows::Float("detBoxScoreThresh", &sherpa_onnx::ocr::OcrLoadOptions::det_box_score_thresh,
                       OcrInitDefaults::kDetBoxScoreThresh),
    OcrInitRows::Float("detUnclipRatio", &sherpa_onnx::ocr::OcrLoadOptions::det_unclip_ratio,
                       OcrInitDefaults::kDetUnclipRatio),
    OcrInitRows::NonNegativeWhole("maxNewTokens", &sherpa_onnx::ocr::OcrLoadOptions::max_new_tokens,
                                  OcrInitDefaults::kMaxNewTokens),
    OcrInitRows::NonNegativeWhole("maxPixels", &sherpa_onnx::ocr::OcrLoadOptions::max_pixels,
                                  OcrInitDefaults::kMaxPixels),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the OCR rows;
 * `modelPaths`: the path map of a custom init. The complete config, or the SoInitError of the
 * first failure (the option rows are checked before any model I/O).
 */
SoInitError ResolveOcrInit(const OptionMap& options, const OptionMap& modelPaths,
                           sherpa_onnx::ocr::OcrEngineConfig* out);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError OcrLoadError(const sherpa_onnx::ocr::OcrInitializeResult& result) {
  return SoLoadError(result.outOfMemory, result.providerFailed,
                     result.error.empty() ? "OCR engine load failed" : result.error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_OCR_INIT_H
