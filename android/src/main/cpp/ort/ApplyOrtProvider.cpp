#include "ort/ApplyOrtProvider.h"

#include <cctype>
#include <cstdio>
#include <string>
#include <vector>

#include "ort/OrtProviderLog.h"

#if defined(__has_include)
#if __has_include(<onnxruntime/core/session/onnxruntime_c_api.h>)
#include <onnxruntime/core/session/onnxruntime_c_api.h>
#elif __has_include(<onnxruntime_c_api.h>)
#include <onnxruntime_c_api.h>
#endif
#if defined(__APPLE__)
#if __has_include(<onnxruntime/core/providers/coreml/coreml_provider_factory.h>)
#include <onnxruntime/core/providers/coreml/coreml_provider_factory.h>
#define SHERPA_ONNX_HAS_COREML_FACTORY 1
#elif __has_include(<coreml_provider_factory.h>)
#include <coreml_provider_factory.h>
#define SHERPA_ONNX_HAS_COREML_FACTORY 1
#elif __has_include("coreml_provider_factory.h")
#include "coreml_provider_factory.h"
#define SHERPA_ONNX_HAS_COREML_FACTORY 1
#elif __has_include(<onnxruntime/coreml_provider_factory.h>)
#include <onnxruntime/coreml_provider_factory.h>
#define SHERPA_ONNX_HAS_COREML_FACTORY 1
#endif
#endif
#if defined(__ANDROID__)
#if __has_include(<onnxruntime/core/providers/nnapi/nnapi_provider_factory.h>)
#include <onnxruntime/core/providers/nnapi/nnapi_provider_factory.h>
#define SHERPA_ONNX_HAS_NNAPI_FACTORY 1
#elif __has_include(<nnapi_provider_factory.h>)
#include <nnapi_provider_factory.h>
#define SHERPA_ONNX_HAS_NNAPI_FACTORY 1
#elif __has_include("nnapi_provider_factory.h")
#include "nnapi_provider_factory.h"
#define SHERPA_ONNX_HAS_NNAPI_FACTORY 1
#endif
#endif
#endif

#define ORT_PROVIDER_LOGI(...) ::sherpa_onnx::OrtProviderLog(__VA_ARGS__)

namespace sherpa_onnx {
namespace {

enum class ProviderKind { kCpu, kXnnpack, kNnapi, kCoreMl, kUnknown };

std::string ToLower(std::string_view raw) {
  std::string out(raw);
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

ProviderKind ParseKind(std::string_view raw) {
  const std::string s = ToLower(raw);
  if (s.empty() || s == "cpu") return ProviderKind::kCpu;
  if (s == "xnnpack") return ProviderKind::kXnnpack;
  if (s == "nnapi") return ProviderKind::kNnapi;
  if (s == "coreml") return ProviderKind::kCoreMl;
  return ProviderKind::kUnknown;
}

std::string JoinAvailable() {
  std::string joined;
  for (const std::string& name : OrtAvailableProviders()) {
    if (!joined.empty()) joined += ", ";
    joined += name;
  }
  return joined;
}

bool HasAvailable(const char* name) {
  for (const std::string& n : OrtAvailableProviders()) {
    if (n == name) return true;
  }
  return false;
}

void ReleaseIfStatus(const OrtApi* api, OrtStatus* status, const char* what,
                     const std::string& available) {
  if (status == nullptr) return;
  const char* msg =
      api != nullptr && api->GetErrorMessage != nullptr ? api->GetErrorMessage(status) : "";
  ORT_PROVIDER_LOGI("Failed to enable %s: %s. Available providers: %s. Fallback to cpu", what,
                    msg != nullptr ? msg : "", available.c_str());
  if (api != nullptr && api->ReleaseStatus != nullptr) {
    api->ReleaseStatus(status);
  }
}

void LogAndRelease(const OrtApi* api, OrtStatus* status, const char* what) {
  if (status == nullptr) return;
  const char* msg = api->GetErrorMessage(status);
  ORT_PROVIDER_LOGI("Failed to apply %s: %s", what, msg != nullptr ? msg : "");
  api->ReleaseStatus(status);
}

int ToIntOr(const std::string& s, int def) {
  try {
    size_t used = 0;
    const int v = std::stoi(s, &used);
    return used == s.size() ? v : def;
  } catch (...) {
    return def;
  }
}

// Session keys of a caller's `coreml:<file>`, applied like sherpa-onnx's GetSessionOptionsImpl does.
void ApplySessionKeys(const OrtApi* api, OrtSessionOptions* options, const OrtOptionMap& keys) {
  for (const auto& kv : keys) {
    const std::string& k = kv.first;
    const std::string& v = kv.second;
    if (k == "GraphOptimizationLevel") {
      LogAndRelease(api,
                    api->SetSessionGraphOptimizationLevel(
                        options, static_cast<GraphOptimizationLevel>(ToIntOr(v, ORT_ENABLE_ALL))),
                    k.c_str());
    } else if (k == "LogSeverityLevel") {
      LogAndRelease(api, api->SetSessionLogSeverityLevel(options, ToIntOr(v, 2)), k.c_str());
    } else if (k == "EnableMemPattern") {
      if (ToIntOr(v, 1) == 0) LogAndRelease(api, api->DisableMemPattern(options), k.c_str());
    } else if (k == "EnableCpuMemArena") {
      if (ToIntOr(v, 1) == 0) LogAndRelease(api, api->DisableCpuMemArena(options), k.c_str());
    } else if (k == "ProfilingFilePrefix") {
#if !defined(_WIN32)
      LogAndRelease(api, api->EnableProfiling(options, v.c_str()), k.c_str());
#endif
    } else if (k.rfind("SessionConfig.", 0) == 0 && k.size() > 14) {
      LogAndRelease(api, api->AddSessionConfigEntry(options, k.c_str() + 14, v.c_str()),
                    k.c_str());
    }
  }
}

#if defined(__APPLE__) && defined(SHERPA_ONNX_HAS_COREML_FACTORY)
void AppendCoreMl(const OrtApi* api, OrtSessionOptions* options, const OrtProviderAttempt& attempt,
                  const std::string& available) {
  // The placement summary (LogOrtSessionPlacement) needs this entry at session creation.
  LogAndRelease(api,
                api->AddSessionConfigEntry(options, "session.record_ep_graph_assignment_info", "1"),
                "session.record_ep_graph_assignment_info");
  std::vector<const char*> keys;
  std::vector<const char*> values;
  for (const auto& kv : attempt.coreml_options) {
    keys.push_back(kv.first.c_str());
    values.push_back(kv.second.c_str());
  }
  OrtStatus* status = api->SessionOptionsAppendExecutionProvider(options, "CoreML", keys.data(),
                                                                 values.data(), keys.size());
  if (status == nullptr) {
    ORT_PROVIDER_LOGI("enabled %s available=%s", attempt.Describe().c_str(), available.c_str());
    return;
  }
  // The options API rejected a key or value: the flags API still gives the format.
  const char* msg = api->GetErrorMessage(status);
  ORT_PROVIDER_LOGI("Failed to enable %s: %s. Fallback to the default CoreML options",
                    attempt.Describe().c_str(), msg != nullptr ? msg : "");
  api->ReleaseStatus(status);
  auto it = attempt.coreml_options.find(kCoreMlModelFormat);
  uint32_t flags = 0;
  if (it != attempt.coreml_options.end() && it->second == kCoreMlMlProgram) {
    flags |= COREML_FLAG_CREATE_MLPROGRAM;
  }
  status = OrtSessionOptionsAppendExecutionProvider_CoreML(options, flags);
  if (status != nullptr) {
    ReleaseIfStatus(api, status, "CoreML", available);
  } else {
    ORT_PROVIDER_LOGI("enabled CoreML flags=0x%x available=%s", flags, available.c_str());
  }
}
#endif

}  // namespace

std::string OrtProviderAttempt::Describe() const {
  if (!IsCoreMl()) return provider;
  auto it = coreml_options.find(kCoreMlModelFormat);
  return std::string("CoreML (ModelFormat=") +
         (it != coreml_options.end() ? it->second : std::string(kCoreMlNeuralNetwork)) + ")";
}

namespace {

// ONNX Runtime's name of an execution provider the `provider` option names ("" = none).
const char* OrtEpName(const std::string& name) {
  if (name == "xnnpack") return "XnnpackExecutionProvider";
  if (name == "nnapi") return "NnapiExecutionProvider";
  if (name == "coreml") return "CoreMLExecutionProvider";
  if (name == "cuda") return "CUDAExecutionProvider";
  if (name == "trt") return "TensorrtExecutionProvider";
  if (name == "directml") return "DmlExecutionProvider";
  if (name == "openvino") return "OpenVINOExecutionProvider";
  return "";
}

// Why `provider` cannot run in this ONNX Runtime ("" = it may): a name no engine
// knows, or a provider ONNX Runtime does not list. sherpa-onnx and the SDK's own
// sessions run such a request on cpu, so the plan is cpu and the engine reports cpu.
// qnn stays as requested (its own artifacts; sherpa-onnx decides). An unknown
// provider list (empty) changes nothing.
std::string UnavailableReason(std::string_view provider) {
  std::string name = ToLower(provider.substr(0, provider.find(':')));
  const size_t b = name.find_first_not_of(" \t");
  name = b == std::string::npos ? std::string() : name.substr(b);
  const size_t e = name.find_last_not_of(" \t");
  name = e == std::string::npos ? std::string() : name.substr(0, e + 1);
  if (name.empty() || name == "cpu" || name == "qnn") return "";
  const std::vector<std::string> available = OrtAvailableProviders();
  if (available.empty()) return "";
  const std::string ep = OrtEpName(name);
  if (ep.empty()) return "Unsupported string: " + name;
  for (const std::string& n : available) {
    if (n == ep) return "";
  }
  return ep + " is not in this ONNX Runtime (available: " + JoinAvailable() + ")";
}

OrtProviderAttempt CpuAttempt() {
  OrtProviderAttempt cpu;
  cpu.provider = "cpu";
  return cpu;
}

// The one attempt `provider` names, or cpu with the reason in `fallback`.
OrtProviderAttempt SingleAttempt(std::string_view provider, std::string* fallback) {
  const std::string unavailable = UnavailableReason(provider);
  if (!unavailable.empty()) {
    *fallback = unavailable;
    return CpuAttempt();
  }
  OrtProviderAttempt a;
  if (!IsCoreMlProvider(provider)) {
    a.provider = std::string(provider);
    return a;
  }
  a.provider = "coreml";
#if defined(__APPLE__)
  CoreMlRequest req = ParseCoreMlRequest(provider);
  if (!req.error.empty()) {
    *fallback = req.error;
    return CpuAttempt();
  }
  a.config_file = req.file;
  a.coreml_options = std::move(req.ep_options);
  a.session_keys = std::move(req.session_keys);
#endif
  return a;
}

}  // namespace

std::vector<OrtProviderAttempt> PlanOrtProviderAttempts(std::string_view provider) {
  std::vector<OrtProviderAttempt> attempts;
  std::string fallback;
  OrtProviderAttempt first = SingleAttempt(provider, &fallback);
  if (!fallback.empty()) ORT_PROVIDER_LOGI("%s. Fallback to cpu", fallback.c_str());
  const ProviderKind kind = ParseKind(first.provider);
  if (kind == ProviderKind::kCoreMl) {
#if defined(__APPLE__)
    // Plain `coreml`: ML Program first on iOS 17+ (and unknown hosts, 0), then
    // ONNX Runtime's default (NeuralNetwork). A caller's file is the one Core ML step.
    const int os_major = CoreMlOsMajor();
    if (first.config_file.empty() && (os_major == 0 || os_major >= kCoreMlMlProgramFirstOsMajor)) {
      OrtProviderAttempt ml_program = first;
      ml_program.coreml_options[kCoreMlModelFormat] = kCoreMlMlProgram;
      attempts.push_back(std::move(ml_program));
    }
    attempts.push_back(std::move(first));
    attempts.push_back(CpuAttempt());
#else
    attempts.push_back(std::move(first));
#endif
    return attempts;
  }
  attempts.push_back(std::move(first));
  if (kind == ProviderKind::kXnnpack || kind == ProviderKind::kNnapi) attempts.push_back(CpuAttempt());
  return attempts;
}

OrtProviderAttempt OrtProviderAttemptFor(std::string_view engine_provider) {
  std::string fallback;
  OrtProviderAttempt a = SingleAttempt(engine_provider, &fallback);
  if (!fallback.empty()) ORT_PROVIDER_LOGI("%s. Fallback to cpu", fallback.c_str());
  return a;
}

void ApplyOrtProviderAttempt(const OrtApi* api, OrtSessionOptions* options,
                             const OrtProviderAttempt& attempt) {
  if (api == nullptr || options == nullptr) return;
  ApplySessionKeys(api, options, attempt.session_keys);

  const ProviderKind kind = ParseKind(attempt.provider);
  if (kind == ProviderKind::kCpu) return;

  const std::string available = JoinAvailable();
  if (kind == ProviderKind::kUnknown) {
    ORT_PROVIDER_LOGI("Unsupported string: %s. Fallback to cpu", attempt.provider.c_str());
    return;
  }

  if (kind == ProviderKind::kXnnpack) {
    if (!HasAvailable("XnnpackExecutionProvider") ||
        api->SessionOptionsAppendExecutionProvider == nullptr) {
      ORT_PROVIDER_LOGI("Available providers: %s. Fallback to cpu!", available.c_str());
      return;
    }
    OrtStatus* status =
        api->SessionOptionsAppendExecutionProvider(options, "XNNPACK", nullptr, nullptr, 0);
    ReleaseIfStatus(api, status, "XNNPACK", available);
    return;
  }

  if (kind == ProviderKind::kNnapi) {
#if defined(__ANDROID__) && defined(SHERPA_ONNX_HAS_NNAPI_FACTORY)
    uint32_t nnapi_flags = 0;
    OrtStatus* status = OrtSessionOptionsAppendExecutionProvider_Nnapi(options, nnapi_flags);
    if (status != nullptr) {
      ReleaseIfStatus(api, status, "NNAPI", available);
    } else {
      ORT_PROVIDER_LOGI("enabled NNAPI available=%s", available.c_str());
    }
#elif defined(__ANDROID__)
    ORT_PROVIDER_LOGI("NNAPI factory header not found at build time. Fallback to cpu");
#else
    ORT_PROVIDER_LOGI("NNAPI is for Android only. Fallback to cpu");
#endif
    return;
  }

  if (kind == ProviderKind::kCoreMl) {
#if defined(__APPLE__) && defined(SHERPA_ONNX_HAS_COREML_FACTORY)
    if (!HasAvailable("CoreMLExecutionProvider")) {
      ORT_PROVIDER_LOGI("Available providers: %s. Fallback to cpu!", available.c_str());
      return;
    }
    AppendCoreMl(api, options, attempt, available);
#elif defined(__APPLE__)
    ORT_PROVIDER_LOGI("CoreML factory header not found at build time. Fallback to cpu");
#else
    ORT_PROVIDER_LOGI("CoreML is for Apple only since onnxruntime>=1.15. Fallback to cpu!");
#endif
    return;
  }
}

void ApplyOrtProvider(const OrtApi* api, OrtSessionOptions* options, std::string_view provider) {
  if (api == nullptr || options == nullptr) return;
  ApplyOrtProviderAttempt(api, options, OrtProviderAttemptFor(provider));
}

void LogOrtProviderFallback(const OrtProviderAttempt& failed, const OrtProviderAttempt& next,
                            const char* what, const char* error) {
  const std::string from = failed.Describe();
  std::string to = next.provider;
  if (failed.IsCoreMl() && next.IsCoreMl()) {
    auto it = next.coreml_options.find(kCoreMlModelFormat);
    to = std::string("ModelFormat=") +
         (it != next.coreml_options.end() ? it->second : std::string(kCoreMlNeuralNetwork));
  }
  ORT_PROVIDER_LOGI("Failed to enable %s for %s: %s. Fallback to %s", from.c_str(),
                    what != nullptr ? what : "session", error != nullptr ? error : "", to.c_str());
}

int LogOrtSessionPlacement(const OrtApi* api, const OrtSession* session,
                           const OrtProviderAttempt& attempt, const char* what) {
  if (!attempt.IsCoreMl() || api == nullptr || session == nullptr) return -1;
#if defined(ORT_API_VERSION) && ORT_API_VERSION >= 24
  if (api->Session_GetEpGraphAssignmentInfo == nullptr) return -1;
  const OrtEpAssignedSubgraph* const* subgraphs = nullptr;
  size_t count = 0;
  OrtStatus* status = api->Session_GetEpGraphAssignmentInfo(session, &subgraphs, &count);
  if (status != nullptr) {
    LogAndRelease(api, status, "Session_GetEpGraphAssignmentInfo");
    return -1;
  }
  size_t partitions = 0;
  size_t coreml_nodes = 0;
  size_t total_nodes = 0;
  for (size_t i = 0; i < count; ++i) {
    const char* ep = nullptr;
    const OrtEpAssignedNode* const* nodes = nullptr;
    size_t n = 0;
    if (OrtStatus* s = api->EpAssignedSubgraph_GetEpName(subgraphs[i], &ep)) {
      api->ReleaseStatus(s);
      continue;
    }
    if (OrtStatus* s = api->EpAssignedSubgraph_GetNodes(subgraphs[i], &nodes, &n)) {
      api->ReleaseStatus(s);
      continue;
    }
    total_nodes += n;
    if (ep != nullptr && std::string(ep) == "CoreMLExecutionProvider") {
      ++partitions;
      coreml_nodes += n;
    }
  }
  auto cache = attempt.coreml_options.find(kCoreMlCacheDirectory);
  ORT_PROVIDER_LOGI("CoreML %s: %s partitions=%zu nodes=%zu of %zu cache=%s",
                    what != nullptr ? what : "session", attempt.Describe().c_str(), partitions,
                    coreml_nodes, total_nodes,
                    cache != attempt.coreml_options.end() ? cache->second.c_str() : "off");
  return static_cast<int>(partitions);
#else
  (void)what;
  return -1;
#endif
}

}  // namespace sherpa_onnx
