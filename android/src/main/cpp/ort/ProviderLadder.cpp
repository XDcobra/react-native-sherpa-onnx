#include "ort/ProviderLadder.h"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ort/OrtProviderLog.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace sherpa_onnx {
namespace {

HostPlatform CompiledPlatform() {
#if defined(__ANDROID__)
  return HostPlatform::kAndroid;
#elif defined(__APPLE__) && TARGET_OS_IPHONE
  return HostPlatform::kIos;
#elif defined(__APPLE__)
  return HostPlatform::kMacos;
#else
  return HostPlatform::kOther;
#endif
}

bool IsKnownProvider(const std::string& name) {
  return name == "cpu" || name == "xnnpack" || name == "nnapi" || name == "coreml" ||
         name == "qnn" || name == "cuda" || name == "trt" || name == "directml" ||
         name == "openvino";
}

PrecheckResult Unavailable(const char* reason, std::string message) {
  PrecheckResult r;
  r.ok = false;
  r.outcome = "unavailable";
  r.reason = reason;
  r.message = std::move(message);
  return r;
}

PrecheckResult Rejected(std::string message) {
  PrecheckResult r;
  r.ok = false;
  r.outcome = "failed";
  r.reason = "options_rejected";
  r.message = std::move(message);
  return r;
}

bool IsApple(HostPlatform p) { return p == HostPlatform::kIos || p == HostPlatform::kMacos; }

std::string PlatformName(HostPlatform p) {
  switch (p) {
    case HostPlatform::kAndroid: return "Android";
    case HostPlatform::kIos: return "iOS";
    case HostPlatform::kMacos: return "macOS";
    default: return "this platform";
  }
}

bool HasOrtProvider(const char* ep, bool* list_known) {
  const std::vector<std::string> available = OrtAvailableProviders();
  *list_known = !available.empty();
  for (const std::string& n : available) {
    if (n == ep) return true;
  }
  return false;
}

// Logs `message` once per process (each distinct message, up to a few dozen).
void LogOnce(const std::string& message) {
  static std::mutex m;
  static std::set<std::string> logged;
  {
    std::lock_guard<std::mutex> lock(m);
    if (logged.size() >= 64 || !logged.insert(message).second) return;
  }
  OrtProviderLog("%s", message.c_str());
}

std::mutex& FactsMutex() {
  static std::mutex m;
  return m;
}
struct FactsOverride {
  bool set = false;
  SherpaBuildFacts facts;
};
FactsOverride& FactsOverrideStorage() {
  static FactsOverride o;
  return o;
}

void AppendJsonString(std::string* out, const std::string& raw) {
  const std::string s = ValidUtf8(raw);
  out->push_back('"');
  for (unsigned char c : s) {
    switch (c) {
      case '"': *out += "\\\""; break;
      case '\\': *out += "\\\\"; break;
      case '\n': *out += "\\n"; break;
      case '\r': *out += "\\r"; break;
      case '\t': *out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          *out += buf;
        } else {
          out->push_back(static_cast<char>(c));
        }
    }
  }
  out->push_back('"');
}

}  // namespace

int SherpaPrebuiltVersionCode(std::string_view version) {
  int parts[3] = {0, 0, 0};
  std::size_t i = 0;
  for (int k = 0; k < 3; ++k) {
    if (i >= version.size() || !std::isdigit(static_cast<unsigned char>(version[i]))) return 0;
    int v = 0;
    while (i < version.size() && std::isdigit(static_cast<unsigned char>(version[i]))) {
      v = v * 10 + (version[i] - '0');
      if (v > 9999) return 0;
      ++i;
    }
    parts[k] = v;
    if (k < 2) {
      if (i >= version.size() || version[i] != '.') return 0;
      ++i;
    }
  }
  if (parts[1] > 99 || parts[2] > 99) return 0;
  return parts[0] * 10000 + parts[1] * 100 + parts[2];
}

SherpaBuildFacts DeriveSherpaBuildFacts(std::string_view version, std::string_view facts_override,
                                        HostPlatform platform, bool arm64, std::string* problem) {
  SherpaBuildFacts f;
  std::string list(facts_override);
  for (char& c : list) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  bool any = false;
  for (char c : list) any = any || !std::isspace(static_cast<unsigned char>(c));
  if (any) {
    std::size_t begin = 0;
    while (begin <= list.size()) {
      std::size_t end = list.find(',', begin);
      if (end == std::string::npos) end = list.size();
      std::string name = list.substr(begin, end - begin);
      const std::size_t b = name.find_first_not_of(" \t");
      const std::size_t e = name.find_last_not_of(" \t");
      name = b == std::string::npos ? "" : name.substr(b, e - b + 1);
      if (name == "nnapi_runtime_check") f.nnapi_runtime_check = true;
      else if (name == "coreml_options") f.coreml_options = true;
      else if (name == "nnapi_xnnpack_options") f.nnapi_xnnpack_options = true;
      else if (name == "qnn") f.qnn = true;
      else if (name == "qnn_engine_config") f.qnn_engine_config = true;
      else if (!name.empty() && name != "none" && problem != nullptr) {
        if (!problem->empty()) *problem += ", ";
        *problem += name;
      }
      begin = end + 1;
    }
    return f;
  }
  const int code = SherpaPrebuiltVersionCode(version);
  f.nnapi_runtime_check = code >= kFirstPrebuiltWithNnapiRuntimeCheck;
  f.coreml_options = code >= kFirstPrebuiltWithCoreMlOptions;
  f.nnapi_xnnpack_options = false;
  // The Android release prebuilts are built with QNN for arm64-v8a only.
  f.qnn = code > 0 && platform == HostPlatform::kAndroid && arm64;
  // No sherpa-onnx C API forwards a QNN configuration yet: only the override sets it.
  f.qnn_engine_config = false;
  return f;
}

SherpaBuildFacts CurrentSherpaBuildFacts() {
  {
    std::lock_guard<std::mutex> lock(FactsMutex());
    if (FactsOverrideStorage().set) return FactsOverrideStorage().facts;
  }
  static const SherpaBuildFacts facts = [] {
#if defined(__aarch64__)
    constexpr bool kArm64 = true;
#else
    constexpr bool kArm64 = false;
#endif
    std::string problem;
    const SherpaBuildFacts f = DeriveSherpaBuildFacts(
        SHERPA_ONNX_PREBUILT_VERSION, SHERPA_ONNX_BUILD_FACTS, CompiledPlatform(), kArm64, &problem);
    if (!problem.empty()) {
      OrtProviderLog("SHERPA_ONNX_BUILD_FACTS names unknown facts (ignored): %s", problem.c_str());
    }
    return f;
  }();
  return facts;
}

void SetSherpaBuildFactsForTesting(const SherpaBuildFacts& facts) {
  std::lock_guard<std::mutex> lock(FactsMutex());
  FactsOverrideStorage() = FactsOverride{true, facts};
}

void ClearSherpaBuildFactsForTesting() {
  std::lock_guard<std::mutex> lock(FactsMutex());
  FactsOverrideStorage() = FactsOverride{};
}

namespace {
thread_local bool t_allocation_failed = false;
std::atomic<std::new_handler> g_previous_new_handler{nullptr};

void RecordingNewHandler() {
  t_allocation_failed = true;
  if (std::new_handler previous = g_previous_new_handler.load()) {
    previous();
    return;
  }
  throw std::bad_alloc();
}

// At SDK load (the static initialisation of this file).
const bool kAllocationFailureHandlerInstalled = (InstallAllocationFailureHandler(), true);
}  // namespace

void InstallAllocationFailureHandler() {
  static std::once_flag once;
  std::call_once(once, [] {
    const std::new_handler previous = std::get_new_handler();
    if (previous != RecordingNewHandler) g_previous_new_handler.store(previous);
    std::set_new_handler(RecordingNewHandler);
  });
}

bool TakeAllocationFailure() {
  (void)kAllocationFailureHandlerInstalled;
  const bool failed = t_allocation_failed;
  t_allocation_failed = false;
  return failed;
}

std::string ValidUtf8(std::string_view text) {
  static constexpr char kReplacement[] = "\xEF\xBF\xBD";
  std::string out;
  out.reserve(text.size());
  std::size_t i = 0;
  while (i < text.size()) {
    const auto b0 = static_cast<unsigned char>(text[i]);
    if (b0 < 0x80) {
      out.push_back(static_cast<char>(b0));
      ++i;
      continue;
    }
    std::size_t len = 0;
    uint32_t cp = 0;
    uint32_t min = 0;
    if ((b0 & 0xE0) == 0xC0) {
      len = 2;
      cp = b0 & 0x1F;
      min = 0x80;
    } else if ((b0 & 0xF0) == 0xE0) {
      len = 3;
      cp = b0 & 0x0F;
      min = 0x800;
    } else if ((b0 & 0xF8) == 0xF0) {
      len = 4;
      cp = b0 & 0x07;
      min = 0x10000;
    } else {
      out += kReplacement;
      ++i;
      continue;
    }
    std::size_t k = 1;
    bool valid = true;
    for (; k < len; ++k) {
      if (i + k >= text.size() || (static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) {
        valid = false;
        break;
      }
      cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3F);
    }
    if (!valid || cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
      out += kReplacement;
      i += valid ? len : k;
      continue;
    }
    out.append(text.substr(i, len));
    i += len;
  }
  return out;
}

std::string ProviderName(std::string_view provider) {
  std::string s(provider.substr(0, provider.find(':')));
  std::size_t b = 0;
  std::size_t e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  s = s.substr(b, e - b);
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s.empty() ? "cpu" : s;
}

bool IsAcceleratedProvider(std::string_view provider) { return ProviderName(provider) != "cpu"; }

std::string OneLineMessage(const std::string& text, std::size_t max) {
  std::string s;
  s.reserve(text.size() < max ? text.size() : max);
  for (char c : text) s.push_back(c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
  std::size_t b = 0;
  std::size_t e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  s = s.substr(b, e - b);
  if (s.size() <= max) return s;
  std::size_t cut = max;
  // Do not end inside a UTF-8 sequence.
  while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
  return s.substr(0, cut);
}

PrecheckResult PrecheckProvider(const ProviderSpec& spec, const EngineTraits& engine) {
  const std::string& name = spec.name;
  if (!IsKnownProvider(name)) {
    return Unavailable("unknown_provider", "No engine knows the execution provider '" + name + "'");
  }
  // Every provider's file is checked, cpu's too: sherpa-onnx exits the process on an
  // unreadable `<name>:<file>` or an empty path (`cpu:`).
  if (!spec.error.empty()) return Rejected(spec.error);
  if (name == "cpu") return PrecheckResult{};

  const HostFacts host = CurrentHostFacts();
  if (name == "qnn") {
    // sherpa-onnx runs QNN through its own QNN code (not ONNX Runtime's EP), for some
    // engines only; elsewhere it exits the process or runs cpu. The SDK adds no QNN.
    if (host.platform != HostPlatform::kAndroid) {
      return Unavailable("platform", "QNN is for Android only, not " + PlatformName(host.platform));
    }
    if (engine.kind == EngineKind::kOwnSession) {
      return Unavailable("not_compiled", "The SDK's own sessions have no QNN path");
    }
    if (!CurrentSherpaBuildFacts().qnn) {
      return Unavailable("not_compiled", "This sherpa-onnx build has no QNN compiled in");
    }
    if (!CurrentSherpaBuildFacts().qnn_engine_config) {
      return Unavailable("not_compiled",
                         "The sherpa-onnx C API of this build passes no QNN backend library or "
                         "context binary, so its QNN path cannot start");
    }
    if (!engine.qnn) {
      return Unavailable("not_compiled",
                         "sherpa-onnx has no QNN implementation for this engine and model");
    }
    return PrecheckResult{};
  }
  if (name == "coreml") {
    if (!IsApple(host.platform)) {
      return Unavailable("platform", "Core ML is for Apple platforms only, not " +
                                         PlatformName(host.platform));
    }
    if (host.platform == HostPlatform::kIos && host.os_major > 0 &&
        (host.os_major < kCoreMlMinIosMajor ||
         (host.os_major == kCoreMlMinIosMajor && host.os_minor < kCoreMlMinIosMinor))) {
      return Unavailable("os_version", "Core ML needs iOS " + std::to_string(kCoreMlMinIosMajor) +
                                           "." + std::to_string(kCoreMlMinIosMinor) +
                                           " or later (this is iOS " +
                                           std::to_string(host.os_major) + "." +
                                           std::to_string(host.os_minor) + ")");
    }
  } else if (name == "nnapi") {
    if (host.platform != HostPlatform::kAndroid) {
      return Unavailable("platform", "NNAPI is for Android only, not " + PlatformName(host.platform));
    }
    if (host.android_api > 0 && host.android_api < kNnapiMinAndroidApi) {
      return Unavailable("os_version", "NNAPI needs Android API level " +
                                           std::to_string(kNnapiMinAndroidApi) +
                                           " or later (this is API " +
                                           std::to_string(host.android_api) + ")");
    }
  }

  const char* ep = OrtEpNameOf(name);
  if (ep[0] != '\0') {
    bool list_known = false;
    if (!HasOrtProvider(ep, &list_known) && list_known) {
      return Unavailable("not_compiled",
                         std::string(ep) + " is not in this ONNX Runtime");
    }
  }

  if (engine.kind == EngineKind::kSherpa && name == "nnapi" && !CurrentSherpaBuildFacts().nnapi_runtime_check) {
    return Unavailable("not_compiled",
                       "This sherpa-onnx build compiles NNAPI out (it checks the Android API level "
                       "at build time); the SDK's own sessions can still use nnapi");
  }

  // Compute units that do not exist on this iOS version: Core ML API of iOS 16.
  if (name == "coreml") {
    auto cu = spec.ep_options.find(kCoreMlComputeUnits);
    if (cu != spec.ep_options.end() && cu->second == "CPUAndNeuralEngine" &&
        host.platform == HostPlatform::kIos && host.os_major > 0 &&
        host.os_major < kCoreMlNeuralEngineUnitsIosMajor) {
      return Rejected("MLComputeUnits=CPUAndNeuralEngine needs iOS " +
                      std::to_string(kCoreMlNeuralEngineUnitsIosMajor) + " or later (this is iOS " +
                      std::to_string(host.os_major) + "." + std::to_string(host.os_minor) + ")");
    }
  }

  // The scratch append is real ONNX Runtime code: only where the host facts are this build's own.
  if (host.platform == CompiledPlatform() && (name == "coreml" || name == "xnnpack" ||
                                              name == "nnapi")) {
    OrtProviderAttempt attempt = OrtProviderAttemptFromSpec(spec);
    std::string error;
    if (!CheckOrtProviderOptions(attempt, &error)) return Rejected(error);
  }
  return PrecheckResult{};
}

ProviderStep MakeProviderStep(const ProviderSpec& spec, const EngineTraits& engine) {
  ProviderStep step;
  step.attempt = OrtProviderAttemptFromSpec(spec);
  step.engine_provider = spec.raw.empty() ? "cpu" : spec.raw;
  if (engine.kind != EngineKind::kSherpa || spec.file.empty()) return step;
  // sherpa-onnx splits `<name>:<file>` itself and applies the file's session keys
  // (LogSeverityLevel, GraphOptimizationLevel, SessionConfig.<key>, ...) for every
  // provider; the pre-check has read the file, so its exit on an unreadable file
  // cannot trigger. Which provider keys it applies depends on the prebuilt.
  if (spec.name == "qnn") {
    // sherpa-onnx's speech recognizers take the QNN path only for exactly `qnn`.
    step.engine_provider = "qnn";
    LogOnce("sherpa-onnx engines ignore the file of `qnn:<file>` (their QNN path reads no "
            "provider file); qnn runs with its defaults there.");
    return step;
  }
  const SherpaBuildFacts facts = CurrentSherpaBuildFacts();
  const bool applies_ep_keys = spec.name == "coreml" ? facts.coreml_options
                               : (spec.name == "nnapi" || spec.name == "xnnpack")
                                   ? facts.nnapi_xnnpack_options
                                   : false;
  if (!applies_ep_keys && !spec.ep_options.empty()) {
    std::string keys;
    for (const auto& kv : spec.ep_options) {
      if (!keys.empty()) keys += ", ";
      keys += kv.first;
    }
    LogOnce("sherpa-onnx engines of this build ignore the provider keys of `" + spec.name +
            ":<file>` (" + keys + "); " + spec.name +
            " runs with its defaults there. The session keys of the file apply. The SDK's own "
            "sessions apply every key.");
  }
  return step;
}

void LogProviderStepWon(const ProviderStep& step, const char* what) {
  const char* who = what != nullptr ? what : "engine";
  if (step.attempt.IsCoreMl()) {
    // The attempt names the options the SDK requested; where the nodes run is in
    // ONNX Runtime's log (and LogOrtSessionPlacement for the SDK's own sessions).
    OrtProviderLog("%s: execution provider coreml, %s", who, step.attempt.Describe().c_str());
  } else if (IsAcceleratedProvider(step.attempt.provider)) {
    OrtProviderLog("%s: execution provider %s", who, ProviderName(step.attempt.provider).c_str());
  }
}

namespace ladder_detail {
void LogAttempt(const ProviderAttemptInfo& a, const char* what) {
  if (a.outcome == "created") return;
  OrtProviderLog("%s: execution provider attempt %s: %s (%s)%s%s", what != nullptr ? what : "engine",
                 a.provider.c_str(), a.outcome.c_str(), a.reason.c_str(),
                 a.message.empty() ? "" : ": ", a.message.c_str());
}
}  // namespace ladder_detail

ProviderLadderResult CombineModelResults(
    const std::vector<std::pair<std::string, ProviderLadderResult>>& parts) {
  ProviderLadderResult r;
  r.ok = !parts.empty();
  r.execution_provider = "cpu";
  for (const auto& part : parts) {
    for (ProviderAttemptInfo a : part.second.attempts) {
      a.model = part.first;
      r.attempts.push_back(std::move(a));
    }
    if (!part.second.ok) {
      r.ok = false;
      r.error = part.second.error;
      r.out_of_memory = part.second.out_of_memory;
      r.provider_failed = part.second.provider_failed;
      r.last_provider = part.second.last_provider;
      break;
    }
    if (r.execution_provider == "cpu" && part.second.execution_provider != "cpu" &&
        !part.second.execution_provider.empty()) {
      r.execution_provider = part.second.execution_provider;
      r.step = part.second.step;
    }
  }
  if (!r.ok) r.execution_provider.clear();
  return r;
}

std::string ProviderLadderResult::AttemptsJson() const {
  std::string out = "[";
  for (std::size_t i = 0; i < attempts.size(); ++i) {
    const ProviderAttemptInfo& a = attempts[i];
    if (i > 0) out += ",";
    out += "{\"provider\":";
    AppendJsonString(&out, a.provider);
    if (!a.model.empty()) {
      out += ",\"model\":";
      AppendJsonString(&out, a.model);
    }
    out += ",\"outcome\":";
    AppendJsonString(&out, a.outcome);
    if (!a.reason.empty()) {
      out += ",\"reason\":";
      AppendJsonString(&out, a.reason);
    }
    if (!a.message.empty()) {
      out += ",\"message\":";
      AppendJsonString(&out, a.message);
    }
    out += ",\"durationMs\":" + std::to_string(a.duration_ms) + "}";
  }
  out += "]";
  return out;
}

std::string ProviderLadderResult::ReportJson() const {
  const char* kind = ok ? "ok" : out_of_memory ? "out_of_memory" : provider_failed ? "provider_failed"
                                                                                    : "init_failed";
  std::string out = std::string("{\"kind\":\"") + kind + "\",\"provider\":";
  AppendJsonString(&out, ok ? execution_provider : last_provider);
  out += ",\"attempts\":" + AttemptsJson() + "}";
  return out;
}

}  // namespace sherpa_onnx
