#include "ort/CoreMlConfig.h"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <mutex>

#include "ort/OrtProviderLog.h"

#if defined(__has_include)
#if __has_include(<onnxruntime/core/session/onnxruntime_c_api.h>)
#include <onnxruntime/core/session/onnxruntime_c_api.h>
#elif __has_include(<onnxruntime_c_api.h>)
#include <onnxruntime_c_api.h>
#endif
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <sys/sysctl.h>
#endif

#if defined(__ANDROID__)
#include <android/api-level.h>
#include <sys/system_properties.h>
#endif

#include "ort/QnnRuntime.h"

namespace sherpa_onnx {
namespace {

std::mutex& StateMutex() {
  static std::mutex m;
  return m;
}

HostFacts ReadHostFacts() {
  HostFacts f;
#if defined(__ANDROID__)
  f.platform = HostPlatform::kAndroid;
  f.android_api = android_get_device_api_level();
  // The properties behind Build.SOC_MANUFACTURER / Build.SOC_MODEL exist from Android 12 (API 31).
  if (f.android_api >= 31) {
    auto read = [](const char* name) {
      char value[PROP_VALUE_MAX] = {0};
      const int n = __system_property_get(name, value);
      std::string v(value, n > 0 ? static_cast<size_t>(n) : 0);
      size_t b = 0;
      size_t e = v.size();
      while (b < e && std::isspace(static_cast<unsigned char>(v[b]))) ++b;
      while (e > b && std::isspace(static_cast<unsigned char>(v[e - 1]))) --e;
      return v.substr(b, e - b);
    };
    f.soc_manufacturer = read("ro.soc.manufacturer");
    f.soc_model = read("ro.soc.model");
  }
#elif defined(__APPLE__)
#if TARGET_OS_IPHONE
  f.platform = HostPlatform::kIos;
#else
  f.platform = HostPlatform::kMacos;
#endif
  char buf[64] = {0};
  size_t len = sizeof(buf);
  if (sysctlbyname("kern.osproductversion", buf, &len, nullptr, 0) == 0) {
    std::sscanf(buf, "%d.%d", &f.os_major, &f.os_minor);
  }
#endif
  // Unknown host facts fail open (decision N6): the OS version checks of the pre-check are
  // skipped, so a provider is never reported unavailable from facts the SDK could not read;
  // the attempt is built and fails there if the OS really cannot do it. Logged once.
  const bool unknown =
      (f.platform == HostPlatform::kAndroid && f.android_api <= 0) ||
      ((f.platform == HostPlatform::kIos || f.platform == HostPlatform::kMacos) &&
       f.os_major <= 0);
  if (unknown) {
    OrtProviderLog(
        "Host OS version unknown: the OS version checks of the provider pre-check are skipped");
  }
  return f;
}

struct HostOverride {
  bool set = false;
  HostFacts facts;
};

HostOverride& HostOverrideStorage() {
  static HostOverride o;
  return o;
}

std::string Trim(const std::string& s) {
  size_t b = 0;
  size_t e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return s.substr(b, e - b);
}

std::string ToLower(std::string_view raw) {
  std::string out(raw);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

// sherpa-onnx's ParseConfigFile format: key=value per line, # comments.
bool ReadConfigFile(const std::string& path, OrtOptionMap* out) {
  std::ifstream is(path);
  if (!is.is_open()) return false;
  std::string line;
  while (std::getline(is, line)) {
    line = Trim(line);
    if (line.empty() || line[0] == '#') continue;
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string key = Trim(line.substr(0, eq));
    if (key.empty()) continue;
    (*out)[key] = Trim(line.substr(eq + 1));
  }
  return true;
}

struct ProvidersOverride {
  bool set = false;
  std::vector<std::string> providers;
};

ProvidersOverride& ProvidersOverrideStorage() {
  static ProvidersOverride o;
  return o;
}

}  // namespace

HostFacts CurrentHostFacts() {
  HostFacts f;
  {
    std::lock_guard<std::mutex> lock(StateMutex());
    if (HostOverrideStorage().set) {
      f = HostOverrideStorage().facts;
    } else {
      static const HostFacts facts = ReadHostFacts();
      f = facts;
    }
  }
  ApplyQnnDeviceSimulation(&f);
  f.soc = QnnSocOfDevice(f.soc_manufacturer, f.soc_model);
  return f;
}

void SetHostFactsForTesting(const HostFacts& facts) {
  std::lock_guard<std::mutex> lock(StateMutex());
  HostOverrideStorage() = HostOverride{true, facts};
}

void ClearHostFactsForTesting() {
  std::lock_guard<std::mutex> lock(StateMutex());
  HostOverrideStorage() = HostOverride{};
}

bool IsOrtSessionConfigKey(const std::string& key) {
  return key == "GraphOptimizationLevel" || key == "LogSeverityLevel" ||
         key == "ProfilingFilePrefix" || key == "EnableMemPattern" ||
         key == "EnableCpuMemArena" || key == "DEBUG" || key.rfind("SessionConfig.", 0) == 0;
}

std::string NormalizeProviderEntry(std::string_view entry) {
  const std::string text = Trim(std::string(entry));
  const size_t colon = text.find(':');
  if (colon == std::string::npos) return text;
  const std::string file = Trim(text.substr(colon + 1));
  static const std::string kScheme = "file://";
  if (file.size() < kScheme.size() ||
      ToLower(file.substr(0, kScheme.size())) != kScheme) {
    return text;
  }
  // file:///abs/path or file://localhost/abs/path; the authority is never a host path.
  std::string rest = file.substr(kScheme.size());
  if (ToLower(rest.substr(0, 9)) == "localhost") rest = rest.substr(9);
  std::string path;
  for (size_t i = 0; i < rest.size(); ++i) {
    const auto hex = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    };
    if (rest[i] == '%' && i + 2 < rest.size() && hex(rest[i + 1]) >= 0 &&
        hex(rest[i + 2]) >= 0) {
      path.push_back(static_cast<char>(hex(rest[i + 1]) * 16 + hex(rest[i + 2])));
      i += 2;
    } else {
      path.push_back(rest[i]);
    }
  }
  // One entry stays one path and one attempt: a path with a control character (%0A, %00) is left
  // as the URI it was, which ParseProviderSpec rejects (options_rejected).
  for (const char c : path) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u < 0x20 || u == 0x7F) return text;
  }
  return text.substr(0, colon + 1) + path;
}

ProviderSpec ParseProviderSpec(std::string_view provider) {
  ProviderSpec spec;
  spec.raw = NormalizeProviderEntry(provider);
  const size_t colon = spec.raw.find(':');
  spec.name = ToLower(Trim(colon == std::string::npos ? spec.raw : spec.raw.substr(0, colon)));
  if (spec.name.empty()) spec.name = "cpu";
  if (colon == std::string::npos) return spec;
  spec.file = Trim(spec.raw.substr(colon + 1));
  if (ToLower(spec.file.substr(0, 7)) == "file://") {
    spec.error = "A file URI must not decode to a control character: " + spec.file;
    return spec;
  }
  OrtOptionMap all;
  if (spec.file.empty() || !ReadConfigFile(spec.file, &all)) {
    spec.error = "Failed to open provider config file: " + spec.file;
    return spec;
  }
  for (auto& kv : all) {
    if (IsOrtSessionConfigKey(kv.first)) {
      spec.session_keys.emplace(kv.first, kv.second);
    } else {
      spec.ep_options.emplace(kv.first, kv.second);
    }
  }
  return spec;
}

std::vector<std::string> SplitProviderRequest(std::string_view encoded) {
  std::vector<std::string> out;
  size_t begin = 0;
  while (begin <= encoded.size()) {
    size_t end = encoded.find('\n', begin);
    if (end == std::string_view::npos) end = encoded.size();
    const std::string entry = NormalizeProviderEntry(encoded.substr(begin, end - begin));
    if (!entry.empty()) out.push_back(entry);
    begin = end + 1;
  }
  if (out.empty()) out.push_back("cpu");
  return out;
}

void SetOrtAvailableProvidersForTesting(const std::vector<std::string>& providers) {
  std::lock_guard<std::mutex> lock(StateMutex());
  ProvidersOverrideStorage() = ProvidersOverride{true, providers};
}

void ClearOrtAvailableProvidersForTesting() {
  std::lock_guard<std::mutex> lock(StateMutex());
  ProvidersOverrideStorage() = ProvidersOverride{};
}

std::vector<std::string> OrtAvailableProviders() {
  {
    std::lock_guard<std::mutex> lock(StateMutex());
    if (ProvidersOverrideStorage().set) return ProvidersOverrideStorage().providers;
  }
  static std::once_flag unknown_logged;
  const auto log_unknown = [] {
    std::call_once(unknown_logged, [] {
      OrtProviderLog(
          "ONNX Runtime did not list its execution providers: the provider list checks of the "
          "pre-check are skipped (decision N6, fail open)");
    });
  };
  std::vector<std::string> out;
#if defined(ORT_API_VERSION)
  const OrtApiBase* base = OrtGetApiBase();
  const OrtApi* api = base != nullptr ? base->GetApi(ORT_API_VERSION) : nullptr;
  if (api == nullptr || api->GetAvailableProviders == nullptr) {
    log_unknown();
    return out;
  }
  char** names = nullptr;
  int len = 0;
  OrtStatus* status = api->GetAvailableProviders(&names, &len);
  if (status != nullptr) {
    api->ReleaseStatus(status);
    log_unknown();
    return out;
  }
  for (int i = 0; i < len; ++i) {
    if (names[i] != nullptr) out.emplace_back(names[i]);
  }
  (void)api->ReleaseAvailableProviders(names, len);
#endif
  if (out.empty()) log_unknown();
  return out;
}

}  // namespace sherpa_onnx
