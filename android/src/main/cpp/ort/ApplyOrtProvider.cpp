#include "ort/ApplyOrtProvider.h"

#include <algorithm>

#include <cctype>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "ort/OrtProviderLog.h"
#include "ort/QnnRuntime.h"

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

void LogAndRelease(const OrtApi* api, OrtStatus* status, const char* what) {
  if (status == nullptr) return;
  const char* msg = api->GetErrorMessage(status);
  ORT_PROVIDER_LOGI("Failed to apply %s: %s", what, msg != nullptr ? msg : "");
  api->ReleaseStatus(status);
}

// Message of `status` and releases it.
std::string TakeMessage(const OrtApi* api, OrtStatus* status) {
  const char* msg = api->GetErrorMessage(status);
  std::string out = msg != nullptr ? msg : "";
  api->ReleaseStatus(status);
  return out;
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

// Session keys of a caller's `<name>:<file>`, applied like sherpa-onnx's GetSessionOptionsImpl does.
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

bool AppendWithKeys(const OrtApi* api, OrtSessionOptions* options, const char* ep,
                    const OrtOptionMap& keys, std::string* error) {
  if (api->SessionOptionsAppendExecutionProvider == nullptr) {
    *error = "ONNX Runtime cannot append execution providers by name";
    return false;
  }
  std::vector<const char*> k;
  std::vector<const char*> v;
  for (const auto& kv : keys) {
    k.push_back(kv.first.c_str());
    v.push_back(kv.second.c_str());
  }
  if (OrtStatus* status =
          api->SessionOptionsAppendExecutionProvider(options, ep, k.data(), v.data(), k.size())) {
    *error = std::string(ep) + " rejected the options: " + TakeMessage(api, status);
    return false;
  }
  return true;
}

std::mutex& ObserverMutex() {
  static std::mutex m;
  return m;
}

std::function<void(const OrtProviderAttempt&)>& ApplyObserver() {
  static std::function<void(const OrtProviderAttempt&)> observer;
  return observer;
}

}  // namespace

void SetOrtProviderApplyObserverForTesting(std::function<void(const OrtProviderAttempt&)> observer) {
  std::lock_guard<std::mutex> lock(ObserverMutex());
  ApplyObserver() = std::move(observer);
}

std::string OrtProviderAttempt::Describe() const {
  if (!IsCoreMl()) return provider;
  auto it = ep_options.find(kCoreMlModelFormat);
  return std::string("CoreML (ModelFormat=") +
         (it != ep_options.end() ? it->second : std::string(kCoreMlNeuralNetwork)) + ")";
}

const char* OrtEpNameOf(const std::string& name) {
  if (name == "xnnpack") return "XnnpackExecutionProvider";
  if (name == "nnapi") return "NnapiExecutionProvider";
  if (name == "coreml") return "CoreMLExecutionProvider";
  if (name == "qnn") return "QNNExecutionProvider";
  if (name == "cuda") return "CUDAExecutionProvider";
  if (name == "trt") return "TensorrtExecutionProvider";
  if (name == "directml") return "DmlExecutionProvider";
  if (name == "openvino") return "OpenVINOExecutionProvider";
  return "";
}

OrtProviderAttempt OrtProviderAttemptFromSpec(const ProviderSpec& spec) {
  OrtProviderAttempt a;
  a.provider = spec.name;
  a.ep_options = spec.ep_options;
  a.session_keys = spec.session_keys;
  a.config_file = spec.file;
  return a;
}

OrtProviderAttempt OrtProviderAttemptFor(std::string_view engine_provider) {
  const ProviderSpec spec = ParseProviderSpec(engine_provider);
  if (!spec.error.empty()) ORT_PROVIDER_LOGI("%s", spec.error.c_str());
  return OrtProviderAttemptFromSpec(spec);
}

bool AppendOrtProvider(const OrtApi* api, OrtSessionOptions* options,
                       const OrtProviderAttempt& attempt, std::string* error) {
  if (api == nullptr || options == nullptr) return true;
  const std::string& name = attempt.provider;
  if (name == "cpu") return true;
  const char* ep = OrtEpNameOf(name);
  if (ep[0] == '\0') {
    *error = "Unsupported provider: " + name;
    return false;
  }
  if (name == "qnn") {
    // The SDK adds no QNN behaviour: its sessions do not append the QNN EP.
    *error = "The SDK's own sessions do not append the QNN execution provider";
    return false;
  }
  if (!HasAvailable(ep) && !OrtAvailableProviders().empty()) {
    *error = std::string(ep) + " is not in this ONNX Runtime (available: " + JoinAvailable() + ")";
    return false;
  }
  // The placement summary (LogOrtSessionPlacement) needs this entry at session creation.
  if (api->AddSessionConfigEntry != nullptr) {
    if (OrtStatus* s =
            api->AddSessionConfigEntry(options, "session.record_ep_graph_assignment_info", "1")) {
      api->ReleaseStatus(s);
    }
  }
  if (name == "xnnpack") {
    OrtOptionMap xnnpack_keys;
    if (!ParseXnnpackOptions(attempt.ep_options, &xnnpack_keys, error)) return false;
    return AppendWithKeys(api, options, "XNNPACK", xnnpack_keys, error);
  }
  if (name == "nnapi") {
#if defined(__ANDROID__) && defined(SHERPA_ONNX_HAS_NNAPI_FACTORY)
    uint32_t flags = 0;
    if (!ParseNnapiFlags(attempt.ep_options, &flags, error)) return false;
    if (OrtStatus* status = OrtSessionOptionsAppendExecutionProvider_Nnapi(options, flags)) {
      *error = "NNAPI rejected the options: " + TakeMessage(api, status);
      return false;
    }
    return true;
#elif defined(__ANDROID__)
    *error = "The NNAPI factory header was not found at build time";
    return false;
#else
    *error = "NNAPI is for Android only";
    return false;
#endif
  }
  if (name == "coreml") {
#if defined(__APPLE__) && defined(SHERPA_ONNX_HAS_COREML_FACTORY)
    return AppendWithKeys(api, options, "CoreML", attempt.ep_options, error);
#elif defined(__APPLE__)
    *error = "The CoreML factory header was not found at build time";
    return false;
#else
    *error = "CoreML is for Apple only";
    return false;
#endif
  }
  *error = std::string(ep) + " cannot be appended by name here";
  return false;
}

bool CheckOrtProviderOptions(const OrtProviderAttempt& attempt, std::string* error) {
#if defined(ORT_API_VERSION)
  const std::string& name = attempt.provider;
  if (name == "cpu" || name == "qnn") return true;
  const OrtApiBase* base = OrtGetApiBase();
  const OrtApi* api = base != nullptr ? base->GetApi(ORT_API_VERSION) : nullptr;
  if (api == nullptr) return true;
  OrtSessionOptions* options = nullptr;
  if (OrtStatus* s = api->CreateSessionOptions(&options)) {
    api->ReleaseStatus(s);
    return true;
  }
  const bool ok = AppendOrtProvider(api, options, attempt, error);
  api->ReleaseSessionOptions(options);
  return ok;
#else
  (void)attempt;
  (void)error;
  return true;
#endif
}

bool ParseNnapiFlags(const OrtOptionMap& keys, uint32_t* flags, std::string* error) {
  // The values of NNAPI_FLAG_* in nnapi_provider_factory.h, defined here so the parsing builds and
  // is tested where that header is not available; checked against the header when it is.
  constexpr uint32_t kUseFp16 = 0x001;
  constexpr uint32_t kUseNchw = 0x002;
  constexpr uint32_t kCpuDisabled = 0x004;
  constexpr uint32_t kCpuOnly = 0x008;
#if defined(SHERPA_ONNX_HAS_NNAPI_FACTORY)
  static_assert(kUseFp16 == NNAPI_FLAG_USE_FP16, "NNAPI_FLAG_USE_FP16");
  static_assert(kUseNchw == NNAPI_FLAG_USE_NCHW, "NNAPI_FLAG_USE_NCHW");
  static_assert(kCpuDisabled == NNAPI_FLAG_CPU_DISABLED, "NNAPI_FLAG_CPU_DISABLED");
  static_assert(kCpuOnly == NNAPI_FLAG_CPU_ONLY, "NNAPI_FLAG_CPU_ONLY");
#endif
  uint32_t result = 0;
  for (const auto& kv : keys) {
    uint32_t bit = 0;
    if (kv.first == "NNAPI_FLAG_USE_FP16") bit = kUseFp16;
    else if (kv.first == "NNAPI_FLAG_USE_NCHW") bit = kUseNchw;
    else if (kv.first == "NNAPI_FLAG_CPU_DISABLED") bit = kCpuDisabled;
    else if (kv.first == "NNAPI_FLAG_CPU_ONLY") bit = kCpuOnly;
    else {
      *error = "NNAPI has no option " + kv.first;
      return false;
    }
    if (kv.second == "1" || kv.second == "true") {
      result |= bit;
    } else if (kv.second != "0" && kv.second != "false") {
      *error = "Invalid value '" + kv.second + "' for " + kv.first + "; use 0, 1, true or false";
      return false;
    }
  }
  if ((result & kCpuDisabled) && (result & kCpuOnly)) {
    *error = "NNAPI_FLAG_CPU_DISABLED and NNAPI_FLAG_CPU_ONLY cannot both be set";
    return false;
  }
  *flags = result;
  return true;
}

bool ParseXnnpackOptions(const OrtOptionMap& keys, OrtOptionMap* out, std::string* error) {
  OrtOptionMap result;
  for (const auto& kv : keys) {
    // Session keys are applied to the session, not to the EP (sherpa-onnx removes them first).
    if (IsOrtSessionConfigKey(kv.first)) continue;
    if (kv.first != "intra_op_num_threads") {
      *error = "Unknown XNNPACK option: " + kv.first;
      return false;
    }
    // ONNX Runtime reads the value with std::stoi, which also accepts "2abc" and negative
    // numbers; sherpa-onnx takes at most 9 digits so that it fits in an int.
    const std::string& value = kv.second;
    if (value.empty() || value.size() > 9 ||
        value.find_first_not_of("0123456789") != std::string::npos) {
      *error = "Invalid value '" + value + "' for XNNPACK option " + kv.first + "; use a number >= 0";
      return false;
    }
    result[kv.first] = value;
  }
  *out = std::move(result);
  return true;
}

void ApplyOrtProviderAttempt(const OrtApi* api, OrtSessionOptions* options,
                             const OrtProviderAttempt& attempt) {
  if (api == nullptr || options == nullptr) return;
  {
    std::lock_guard<std::mutex> lock(ObserverMutex());
    if (ApplyObserver()) ApplyObserver()(attempt);
  }
  ApplySessionKeys(api, options, attempt.session_keys);
  std::string error;
  if (!AppendOrtProvider(api, options, attempt, &error)) {
    throw std::runtime_error(error);
  }
  if (attempt.provider != "cpu") {
    ORT_PROVIDER_LOGI("enabled %s available=%s", attempt.Describe().c_str(),
                      JoinAvailable().c_str());
  }
}

void ApplyOrtProvider(const OrtApi* api, OrtSessionOptions* options, std::string_view provider) {
  if (api == nullptr || options == nullptr) return;
  try {
    ApplyOrtProviderAttempt(api, options, OrtProviderAttemptFor(provider));
  } catch (const std::exception& e) {
    ORT_PROVIDER_LOGI("Failed to enable %s: %s. Staying on cpu", std::string(provider).c_str(),
                      e.what());
  }
}

bool EpOmitsAssignedNodes(const std::string& provider) { return provider == "xnnpack"; }

size_t SumOpCounts(const OrtOpCounts& counts) {
  size_t total = 0;
  for (const auto& kv : counts) total += kv.second;
  return total;
}

OrtSessionPlacement DerivePlacementWithBaseline(OrtSessionPlacement recorded, const OrtOpCounts& baseline) {
  if (!recorded.ep_omitted) return recorded;
  OrtSessionPlacement out = recorded;
  const size_t baseline_nodes = SumOpCounts(baseline);
  if (baseline_nodes == 0) {
    out.known = false;
    return out;
  }
  out.known = true;
  // Per operator type: what the cpu graph has and the other EPs did not record is the provider's.
  size_t derived = 0;
  for (const auto& kv : baseline) {
    auto other = recorded.other_ops.find(kv.first);
    const size_t others = other != recorded.other_ops.end() ? other->second : 0;
    if (kv.second > others) derived += kv.second - others;
  }
  out.ep_nodes = derived;
  // How the nodes group is not recorded for the single-node assignments: the recorded subgraphs
  // under the provider (fused groups), or one when it took anything.
  out.partitions = derived > 0 ? std::max<size_t>(recorded.partitions, 1) : 0;
  out.total_nodes = baseline_nodes;
  return out;
}

namespace {

// Visits every recorded node: (ep name, operator type).
template <typename Fn>
bool ForEachAssignedNode(const OrtApi* api, const OrtSession* session, Fn&& fn) {
#if defined(ORT_API_VERSION) && ORT_API_VERSION >= 24
  if (api == nullptr || session == nullptr || api->Session_GetEpGraphAssignmentInfo == nullptr ||
      api->EpAssignedNode_GetOperatorType == nullptr) {
    return false;
  }
  const OrtEpAssignedSubgraph* const* subgraphs = nullptr;
  size_t count = 0;
  if (OrtStatus* status = api->Session_GetEpGraphAssignmentInfo(session, &subgraphs, &count)) {
    api->ReleaseStatus(status);
    return false;
  }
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
    for (size_t k = 0; k < n; ++k) {
      const char* op = nullptr;
      if (OrtStatus* s = api->EpAssignedNode_GetOperatorType(nodes[k], &op)) {
        api->ReleaseStatus(s);
        op = nullptr;
      }
      fn(ep != nullptr ? ep : "", op != nullptr ? op : "");
    }
  }
  return true;
#else
  (void)api;
  (void)session;
  (void)fn;
  return false;
#endif
}

}  // namespace

OrtOpCounts GetOrtSessionOpCounts(const OrtApi* api, const OrtSession* session) {
  OrtOpCounts counts;
  ForEachAssignedNode(api, session, [&](const char*, const char* op) { ++counts[op]; });
  return counts;
}

size_t GetOrtSessionAssignedNodes(const OrtApi* api, const OrtSession* session) {
  return SumOpCounts(GetOrtSessionOpCounts(api, session));
}

OrtSessionPlacement GetOrtSessionPlacement(const OrtApi* api, const OrtSession* session,
                                           const OrtProviderAttempt& attempt) {
  OrtSessionPlacement out;
  if (attempt.provider == "cpu" || api == nullptr || session == nullptr) return out;
  const char* ep_name = OrtEpNameOf(attempt.provider);
  if (ep_name[0] == '\0') return out;
#if defined(ORT_API_VERSION) && ORT_API_VERSION >= 24
  if (api->Session_GetEpGraphAssignmentInfo == nullptr) return out;
  const OrtEpAssignedSubgraph* const* subgraphs = nullptr;
  size_t count = 0;
  OrtStatus* status = api->Session_GetEpGraphAssignmentInfo(session, &subgraphs, &count);
  if (status != nullptr) {
    LogAndRelease(api, status, "Session_GetEpGraphAssignmentInfo");
    return out;
  }
  out.known = true;
  out.ep_omitted = EpOmitsAssignedNodes(attempt.provider);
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
    out.total_nodes += n;
    const bool own = ep != nullptr && std::string(ep) == ep_name;
    if (own) {
      ++out.partitions;
      out.ep_nodes += n;
    }
    if (out.ep_omitted && !own && api->EpAssignedNode_GetOperatorType != nullptr) {
      for (size_t k = 0; k < n; ++k) {
        const char* op = nullptr;
        if (OrtStatus* s = api->EpAssignedNode_GetOperatorType(nodes[k], &op)) {
          api->ReleaseStatus(s);
          continue;
        }
        if (op != nullptr) ++out.other_ops[op];
      }
    }
  }
#else
  (void)ep_name;
#endif
  return out;
}

bool AppendQnnForProbe(const OrtApi* api, OrtSessionOptions* options, const OrtProviderAttempt& attempt,
                       std::string* error) {
  if (api == nullptr || options == nullptr) return true;
  ApplySessionKeys(api, options, attempt.session_keys);
  if (api->AddSessionConfigEntry != nullptr) {
    if (OrtStatus* s = api->AddSessionConfigEntry(options, "session.record_ep_graph_assignment_info", "1")) {
      api->ReleaseStatus(s);
    }
  }
  if (QnnBackendLibrary() == kQnnBackendLibrary) {
    return AppendWithKeys(api, options, "QNN", attempt.ep_options, error);
  }
  // ORT also locates libQnnSystem.so relative to backend_path. backend_type
  // would select a bare name and is mutually exclusive with backend_path.
  if (!PinQnnEngineLibraries(error)) return false;
  const std::string backend = QnnBackendLibrary();
  OrtOptionMap keys = attempt.ep_options;
  const auto path = keys.emplace("backend_path", backend).first;
  if (keys.count("backend_type") || path->second != backend) {
    *error = "QNN provider options conflict with the prepared runtime in " + backend;
    return false;
  }
  return AppendWithKeys(api, options, "QNN", keys, error);
}

int LogOrtSessionPlacement(const OrtApi* api, const OrtSession* session,
                           const OrtProviderAttempt& attempt, const char* what) {
  const OrtSessionPlacement p = GetOrtSessionPlacement(api, session, attempt);
  if (!p.known) return -1;
  if (p.ep_omitted) {
    // XNNPACK's single-node assignments are not recorded (OrtSessionPlacement::ep_omitted); the
    // nodes of the other providers are, and so are the Transposes its layout pass inserts.
    ORT_PROVIDER_LOGI("%s %s: %s its nodes are not reported by ONNX Runtime; %zu nodes recorded on other providers or inserted by its layout pass",
                      OrtEpNameOf(attempt.provider), what != nullptr ? what : "session",
                      attempt.Describe().c_str(), SumOpCounts(p.other_ops));
    return -1;
  }
  auto cache = attempt.ep_options.find(kCoreMlCacheDirectory);
  ORT_PROVIDER_LOGI("%s %s: %s partitions=%zu nodes=%zu of %zu%s%s", OrtEpNameOf(attempt.provider),
                    what != nullptr ? what : "session", attempt.Describe().c_str(), p.partitions,
                    p.ep_nodes, p.total_nodes,
                    attempt.IsCoreMl() ? " cache=" : "",
                    attempt.IsCoreMl()
                        ? (cache != attempt.ep_options.end() ? cache->second.c_str() : "off")
                        : "");
  return static_cast<int>(p.partitions);
}

}  // namespace sherpa_onnx
