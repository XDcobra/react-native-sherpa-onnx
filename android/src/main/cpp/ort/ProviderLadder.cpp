#include "ort/ProviderLadder.h"

#include <cctype>
#include <string>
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
  const std::string name = ProviderName(step.attempt.provider);
  if (!step.attempt.IsCoreMl() || step.cache_dir.empty()) return name;
  const CoreMlCacheSummary s = SummarizeCoreMlCache(step.cache_dir);
  if (s.ml_program + s.neural_network == 0) {
    OrtProviderLog("CoreML took no part of %s (no compiled partition in %s): running on cpu",
                   what != nullptr ? what : "the engine", step.cache_dir.c_str());
    return "cpu";
  }
  return name;
}

void LogProviderStepWon(const ProviderStep& step, const std::string& reported, const char* what) {
  if (!step.attempt.IsCoreMl()) {
    if (IsAcceleratedProvider(step.attempt.provider) || reported != "cpu") {
      OrtProviderLog("%s: execution provider %s", what != nullptr ? what : "engine",
                     reported.c_str());
    }
    return;
  }
  const CoreMlCacheSummary s = SummarizeCoreMlCache(step.cache_dir);
  OrtProviderLog(
      "%s: execution provider %s, %s, sessions=%d compiled partitions MLProgram=%d "
      "NeuralNetwork=%d, MLProgram partitions that did not compile=%d",
      what != nullptr ? what : "engine", reported.c_str(), step.attempt.Describe().c_str(),
      s.sessions, s.ml_program, s.neural_network, s.ml_program_failed);
}

}  // namespace sherpa_onnx
