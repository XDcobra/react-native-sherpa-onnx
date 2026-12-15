#pragma once

#include "../common/SoReleaseNoThrow.h"
#include "OcrBackend.h"
#include "OcrEngineConfig.h"
#include "OcrRecognizeContext.h"
#include "OcrReadingOrder.h"
#include "OcrTypes.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace sherpa_onnx {
namespace ocr {

/**
 * Lifecycle + multi-frame orchestration over an OcrBackend.
 * Image pixels come from ImageRegistry (zero-copy GetFrameRgbPtr).
 */
class OcrEngine {
 public:
  using ProgressFn = OcrProgressFn;
  using CancelFn = OcrCancelFn;

  struct RecognizeOptions {
    /** Empty → all frames in the image buffer. */
    std::vector<int> frame_indices;
    OcrGranularity granularity = OcrGranularity::kLine;
    ProgressFn progress;
    CancelFn cancel;
    int progress_min_interval_ms = kOcrProgressMinIntervalMs;
    /** `v1;family=…` from TS. Empty → family default instruction. */
    std::string recognize_spec;
    /**
     * Reading order for line-level families (ppocr, doctr, paddleocr_vl
     * spotting): columns left→right (ltr) or right→left (rtl, e.g. manga).
     */
    OcrReadingDirection reading_direction = OcrReadingDirection::kLtr;
  };

  struct RecognizeOutcome {
    bool ok = false;
    bool cancelled = false;
    OcrResult result;
    std::string errorCode;
    std::string errorMessage;
    std::string family;
  };

  OcrEngine() = default;
  ~OcrEngine() { sherpaonnx::SoReleaseNoThrow([this] { Release(); }); }
  OcrEngine(const OcrEngine&) = delete;
  OcrEngine& operator=(const OcrEngine&) = delete;

  /**
   * Loads the backend of the resolved config (ResolveOcrInit; sherpa-onnx-ocr-init.h). Never
   * throws: the result says what happened (success, out of memory, provider failure, the attempt
   * report). A config that breaks an invariant is rejected; num_threads / max_side_len below 1
   * take their default (the last-line safety net for a caller that builds a config itself).
   */
  OcrInitializeResult Initialize(const OcrEngineConfig& config);
  RecognizeOutcome RecognizeMulti(const std::string& image_buffer_id,
                                  const RecognizeOptions& options);
  void Release();
  /** The engine registry's release hook (common/init/SoEngineRegistry.h). */
  void release() { Release(); }
  bool IsLoaded() const { return backend_ != nullptr; }
  const char* Family() const;
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string ExecutionProvider() const;
  /**
   * The attempt report of the last Load, success or failure
   * (ProviderLadderResult::ReportJson); "" when it failed before its attempt list.
   */
  std::string ProviderReport() const;

 private:
  std::unique_ptr<OcrBackend> backend_;
  std::string execution_provider_ = "cpu";
  std::string provider_report_;
  OcrLoadOptions options_{};
  mutable std::mutex mutex_;
};

}  // namespace ocr
}  // namespace sherpa_onnx
