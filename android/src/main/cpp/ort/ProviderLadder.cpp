#include "ort/ProviderLadder.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "ort/OrtProviderLog.h"

#if defined(__has_include)
#if __has_include(<onnxruntime/core/session/onnxruntime_c_api.h>)
#include <onnxruntime/core/session/onnxruntime_c_api.h>
#elif __has_include(<onnxruntime_c_api.h>)
#include <onnxruntime_c_api.h>
#endif
#endif

namespace sherpa_onnx {

std::string ProviderName(std::string_view provider) {
  std::string s(provider.substr(0, provider.find(':')));
  size_t b = 0;
  size_t e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  s = s.substr(b, e - b);
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s.empty() ? "cpu" : s;
}

bool IsAcceleratedProvider(std::string_view provider) { return ProviderName(provider) != "cpu"; }

std::vector<ProviderStep> PlanProviderSteps(std::string_view requested,
                                            const std::vector<std::string>& model_paths) {
  std::vector<ProviderStep> steps;
  for (OrtProviderAttempt& attempt : PlanOrtProviderAttempts(requested, model_paths)) {
    ProviderStep step;
    step.attempt = std::move(attempt);
    step.engine_provider = step.attempt.provider;
    if (step.attempt.IsCoreMl() && !step.attempt.coreml_options.empty()) {
      auto cache = step.attempt.coreml_options.find(kCoreMlCacheDirectory);
      if (cache != step.attempt.coreml_options.end()) step.cache_dir = cache->second;
      const std::string file =
          WriteCoreMlProviderConfig(step.attempt.session_keys, step.attempt.coreml_options);
      // Without the file the engine would get ONNX Runtime's defaults: keep the step honest.
      step.engine_provider = file.empty() ? "coreml" : "coreml:" + file;
    }
    steps.push_back(std::move(step));
  }
  return steps;
}

bool CheckCoreMlStepOptions(const ProviderStep& step, std::string* error) {
#if defined(__APPLE__) && defined(ORT_API_VERSION)
  const OrtApiBase* base = OrtGetApiBase();
  const OrtApi* api = base != nullptr ? base->GetApi(ORT_API_VERSION) : nullptr;
  if (api == nullptr) return true;
  bool available = false;
  for (const std::string& n : OrtAvailableProviders()) {
    if (n == "CoreMLExecutionProvider") available = true;
  }
  if (!available) {
    *error = "CoreMLExecutionProvider is not in this ONNX Runtime";
    return false;
  }
  OrtSessionOptions* options = nullptr;
  if (OrtStatus* s = api->CreateSessionOptions(&options)) {
    api->ReleaseStatus(s);
    return true;
  }
  std::vector<const char*> keys;
  std::vector<const char*> values;
  for (const auto& kv : step.attempt.coreml_options) {
    keys.push_back(kv.first.c_str());
    values.push_back(kv.second.c_str());
  }
  OrtStatus* status = api->SessionOptionsAppendExecutionProvider(options, "CoreML", keys.data(),
                                                                 values.data(), keys.size());
  bool ok = status == nullptr;
  if (!ok) {
    const char* msg = api->GetErrorMessage(status);
    *error = std::string("CoreML rejected the options: ") + (msg != nullptr ? msg : "");
    api->ReleaseStatus(status);
  }
  api->ReleaseSessionOptions(options);
  return ok;
#else
  (void)step;
  (void)error;
  return true;
#endif
}

std::string ReportedProvider(const ProviderStep& step, const char* what) {
  // The provider of the step that won. How many nodes Core ML took is in the log
  // (LogProviderStepWon, LogOrtSessionPlacement); a sherpa-onnx build that ignores the
  // Core ML options writes nothing to the cache, so the cache cannot decide this.
  (void)what;
  return ProviderName(step.attempt.provider);
}

void LogProviderStepWon(const ProviderStep& step, const std::string& reported, const char* what) {
  if (!step.attempt.IsCoreMl()) {
    if (IsAcceleratedProvider(step.attempt.provider) || reported != "cpu") {
      OrtProviderLog("%s: execution provider %s", what != nullptr ? what : "engine",
                     reported.c_str());
    }
    return;
  }
  // The step names the options the SDK requested; whether the engine applied them
  // and where the nodes run is not known here (ONNX Runtime logs the placement).
  const CoreMlCacheSummary s = SummarizeCoreMlCache(step.cache_dir);
  OrtProviderLog(
      "%s: execution provider %s, step %s (requested options), cache: sessions=%d compiled "
      "partitions MLProgram=%d NeuralNetwork=%d, MLProgram partitions that did not compile=%d%s",
      what != nullptr ? what : "engine", reported.c_str(), step.attempt.Describe().c_str(),
      s.sessions, s.ml_program, s.neural_network, s.ml_program_failed,
      s.sessions == 0 ? " (no compiled model in the cache: the engine did not use the cache "
                        "directory, or Core ML took no node)"
                      : "");
}

std::string StepFailureMarkerPath(const ProviderStep& step) {
  if (step.cache_dir.empty()) return "";
  return step.cache_dir + "/failed-step.txt";
}

bool ReadStepFailureMarker(const ProviderStep& step, std::string* reason) {
  const std::string path = StepFailureMarkerPath(step);
  if (path.empty()) return false;
  std::ifstream is(path);
  if (!is.is_open()) return false;
  std::string line;
  std::string os;
  std::string runtime;
  std::string phase;
  std::string error;
  bool has_os = false;
  bool has_runtime = false;
  while (std::getline(is, line)) {
    if (line.rfind("os=", 0) == 0) {
      os = line.substr(3);
      has_os = true;
    }
    if (line.rfind("sherpa-onnx=", 0) == 0) {
      runtime = line.substr(12);
      has_runtime = true;
    }
    if (line.rfind("phase=", 0) == 0) phase = line.substr(6);
    if (line.rfind("error=", 0) == 0) error = line.substr(6);
  }
  is.close();
  // Not a complete marker (another writer, an old format): no skip, and it stays.
  if (!has_os || !has_runtime) return false;
  if (os != CoreMlOsIdentity() || runtime != CoreMlRuntimeIdentity()) {
    // Another OS version or build, or another sherpa-onnx build: the step may work now.
    std::error_code ec;
    std::filesystem::remove(path, ec);
    OrtProviderLog("CoreML failure marker %s from OS %s, sherpa-onnx %s removed (now %s, %s)",
                   path.c_str(), os.c_str(), runtime.c_str(), CoreMlOsIdentity().c_str(),
                   CoreMlRuntimeIdentity().c_str());
    return false;
  }
  if (reason != nullptr) *reason = (phase.empty() ? "" : phase + ": ") + error;
  return true;
}

void WriteStepFailureMarker(const ProviderStep& step, const std::string& phase,
                            const std::string& error) {
  const std::string path = StepFailureMarkerPath(step);
  if (path.empty()) return;
  std::string one_line = error;
  for (char& c : one_line) {
    if (c == '\n' || c == '\r') c = ' ';
  }
  if (one_line.size() > 400) one_line.resize(400);
  std::ostringstream os;
  os << "# A CoreML step that failed at init; later inits with the same OS version and build and\n"
        "# the same sherpa-onnx build skip it.\n";
  os << "os=" << CoreMlOsIdentity() << "\n";
  os << "sherpa-onnx=" << CoreMlRuntimeIdentity() << "\n";
  os << "step=" << step.attempt.Describe() << "\n";
  os << "phase=" << phase << "\n";
  os << "error=" << one_line << "\n";
  // Written whole (temp file + rename): an init that reads it at the same time
  // never sees half a marker.
  if (!CoreMlWriteFileAtomically(path, os.str())) {
    OrtProviderLog("Failed to write the CoreML failure marker %s", path.c_str());
  }
}

void LogProviderStepSkipped(const ProviderStep& step, const OrtProviderAttempt& next,
                            const char* what, const std::string& reason) {
  std::string to = next.provider;
  if (next.IsCoreMl()) {
    auto it = next.coreml_options.find(kCoreMlModelFormat);
    to = std::string("ModelFormat=") +
         (it != next.coreml_options.end() ? it->second : std::string(kCoreMlNeuralNetwork));
  }
  OrtProviderLog("Skipping %s for %s: it failed before on this OS (%s). Fallback to %s",
                 step.attempt.Describe().c_str(), what != nullptr ? what : "engine", reason.c_str(),
                 to.c_str());
}

}  // namespace sherpa_onnx
