#include "OcrBackendLoad.h"

#include <exception>
#include <utility>

#include "ort/NativeRunGuard.h"
#include "ort/OomInjection.h"

namespace sherpa_onnx {
namespace ocr {
namespace {

void ReleaseQuietly(std::unique_ptr<OcrBackend>* backend) {
  if (*backend == nullptr) return;
  try {
    (*backend)->Release();
  } catch (...) {
  }
  backend->reset();
}

}  // namespace

OcrBackendLoad LoadOcrBackend(const std::string& family, const std::string& model_dir,
                              const OcrLoadOptions& options, const OcrBackendFactory& create) {
  OcrBackendLoad out;
  const std::string requested = options.provider.empty() ? "cpu" : options.provider;
  out.ladder = RunProviderLadder(
      requested, "ocr",
      [&](const ProviderStep& step, std::string* error) {
        OcrLoadOptions step_options = options;
        step_options.provider = step.engine_provider;
        std::unique_ptr<OcrBackend> candidate = create(family);
        try {
          SHERPAONNX_INJECT_OOM("ocr", kInit);
          candidate->Load(model_dir, step_options);
        } catch (const std::exception& e) {
          // A half-loaded backend keeps its memory: release it before anything else,
          // also before out of memory ends the attempt list.
          ReleaseQuietly(&candidate);
          if (sherpaonnx::IsOutOfMemory(e)) throw;
          *error = e.what() != nullptr ? e.what() : "unknown";
          return false;
        } catch (...) {
          ReleaseQuietly(&candidate);
          throw;
        }
        out.backend = std::move(candidate);
        return true;
      },
      EngineKind::kOwnSession);
  if (!out.ladder.ok) out.backend.reset();
  return out;
}

}  // namespace ocr
}  // namespace sherpa_onnx
