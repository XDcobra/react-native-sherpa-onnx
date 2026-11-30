#include "ort/CoreMlConfig.h"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>

#include "ort/OrtProviderLog.h"

#if defined(__APPLE__) || defined(__ANDROID__) || defined(__linux__)
#include <unistd.h>
#endif

#if defined(__has_include)
#if __has_include(<onnxruntime/core/session/onnxruntime_c_api.h>)
#include <onnxruntime/core/session/onnxruntime_c_api.h>
#elif __has_include(<onnxruntime_c_api.h>)
#include <onnxruntime_c_api.h>
#endif
#endif

#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

namespace fs = std::filesystem;

namespace sherpa_onnx {
namespace {

std::mutex& StateMutex() {
  static std::mutex m;
  return m;
}

struct OsVersion {
  int major = 0;
  int minor = 0;
};

OsVersion ReadOsVersion() {
  OsVersion v;
#if defined(__APPLE__)
  char buf[64] = {0};
  size_t len = sizeof(buf);
  if (sysctlbyname("kern.osproductversion", buf, &len, nullptr, 0) == 0) {
    std::sscanf(buf, "%d.%d", &v.major, &v.minor);
  }
#endif
  return v;
}

OsVersion& OsVersionStorage() {
  static OsVersion v = ReadOsVersion();
  return v;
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

uint64_t Fnv1a(std::string_view s) {
  uint64_t h = 1469598103934665603ULL;
  for (unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ULL;
  }
  return h;
}

// Writes `content` to a temp file next to `path` and renames it over `path`:
// an engine that reads the file while another init writes it never sees half of it.
bool WriteFileAtomically(const std::string& path, const std::string& content) {
  static std::atomic<uint64_t> counter{0};
#if defined(__APPLE__) || defined(__ANDROID__) || defined(__linux__)
  const std::string tmp = path + ".tmp" + std::to_string(::getpid()) + "-" +
                          std::to_string(counter.fetch_add(1));
#else
  const std::string tmp = path + ".tmp" + std::to_string(counter.fetch_add(1));
#endif
  {
    std::ofstream os(tmp, std::ios::trunc);
    if (!os.is_open()) return false;
    os << content;
    if (!os.good()) return false;
  }
  std::error_code ec;
  fs::rename(tmp, path, ec);
  if (ec) {
    fs::remove(tmp, ec);
    return false;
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

void SetCoreMlOsVersionForTesting(int major, int minor) {
  std::lock_guard<std::mutex> lock(StateMutex());
  OsVersionStorage() = OsVersion{major, minor};
}

int CoreMlOsMajor() {
  std::lock_guard<std::mutex> lock(StateMutex());
  return OsVersionStorage().major;
}

bool IsCoreMlProvider(std::string_view provider) {
  const std::string s = ToLower(Trim(std::string(provider)));
  return s == "coreml" || s.rfind("coreml:", 0) == 0;
}

bool IsOrtSessionConfigKey(const std::string& key) {
  return key == "GraphOptimizationLevel" || key == "LogSeverityLevel" ||
         key == "ProfilingFilePrefix" || key == "EnableMemPattern" ||
         key == "EnableCpuMemArena" || key == "DEBUG" || key.rfind("SessionConfig.", 0) == 0;
}

CoreMlRequest ParseCoreMlRequest(std::string_view provider) {
  CoreMlRequest req;
  if (!IsCoreMlProvider(provider)) return req;
  const std::string s = Trim(std::string(provider));
  const size_t colon = s.find(':');
  if (colon == std::string::npos) return req;
  req.file = Trim(s.substr(colon + 1));
  OrtOptionMap all;
  if (req.file.empty() || !ReadConfigFile(req.file, &all)) {
    req.error = "Failed to open provider config file: " + req.file;
    return req;
  }
  for (auto& kv : all) {
    if (IsOrtSessionConfigKey(kv.first)) {
      req.session_keys.emplace(kv.first, kv.second);
    } else {
      req.ep_options.emplace(kv.first, kv.second);
    }
  }
  return req;
}

std::string WriteCoreMlProviderConfig(const OrtOptionMap& keys) {
  std::ostringstream content;
  content << "# Written by react-native-sherpa-onnx for the CoreML execution provider.\n";
  for (const auto& kv : keys) content << kv.first << "=" << kv.second << "\n";
  const std::string text = content.str();
  std::error_code ec;
  const std::string dir = (fs::temp_directory_path(ec) / "sherpa-onnx-coreml").string();
  fs::create_directories(dir, ec);
  // One file per content: engines built at the same time share it only when it is the same.
  char name[64];
  std::snprintf(name, sizeof(name), "/provider-%016llx.config",
                static_cast<unsigned long long>(Fnv1a(text)));
  const std::string file = dir + name;
  if (!WriteFileAtomically(file, text)) {
    OrtProviderLog("Failed to write the CoreML provider config %s", file.c_str());
    return "";
  }
  return file;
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
  std::vector<std::string> out;
#if defined(ORT_API_VERSION)
  const OrtApiBase* base = OrtGetApiBase();
  const OrtApi* api = base != nullptr ? base->GetApi(ORT_API_VERSION) : nullptr;
  if (api == nullptr || api->GetAvailableProviders == nullptr) return out;
  char** names = nullptr;
  int len = 0;
  OrtStatus* status = api->GetAvailableProviders(&names, &len);
  if (status != nullptr) {
    api->ReleaseStatus(status);
    return out;
  }
  for (int i = 0; i < len; ++i) {
    if (names[i] != nullptr) out.emplace_back(names[i]);
  }
  (void)api->ReleaseAvailableProviders(names, len);
#endif
  return out;
}

}  // namespace sherpa_onnx
