#pragma once

#include "OcrBackend.h"
#include "OcrRecognizeContext.h"
#include "OcrReadingOrder.h"
#include "OcrTypes.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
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
  ~OcrEngine() { Release(); }
  OcrEngine(const OcrEngine&) = delete;
  OcrEngine& operator=(const OcrEngine&) = delete;

  void Load(const std::string& model_type, const std::string& model_dir,
            const OcrLoadOptions& options);
  RecognizeOutcome RecognizeMulti(const std::string& image_buffer_id,
                                  const RecognizeOptions& options);
  void Release();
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

/** Process-wide engine instances keyed by JS/native instanceId. */
class OcrEngineRegistry {
 public:
  static OcrEngineRegistry& Instance();

  OcrEngine& Create(const std::string& instance_id);
  OcrEngine* Get(const std::string& instance_id);
  /**
   * Keeps the engine alive for the caller: a Destroy during a long recognize only drops
   * the registry's reference, the engine is freed when the recognize lets go of its own.
   */
  std::shared_ptr<OcrEngine> Acquire(const std::string& instance_id);
  bool Destroy(const std::string& instance_id);

 private:
  std::mutex mutex_;
  std::unordered_map<std::string, std::shared_ptr<OcrEngine>> engines_;
};

/** Cancel flags for in-flight recognize operations (operationId). */
class OcrCancelRegistry {
 public:
  static OcrCancelRegistry& Instance();

  void Begin(const std::string& operation_id);
  void RequestCancel(const std::string& operation_id);
  bool IsCancelled(const std::string& operation_id) const;
  void End(const std::string& operation_id);

 private:
  mutable std::mutex mutex_;
  std::unordered_map<std::string, std::shared_ptr<std::atomic<bool>>> flags_;
};

}  // namespace ocr
}  // namespace sherpa_onnx
