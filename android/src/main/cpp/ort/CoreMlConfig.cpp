#include "ort/CoreMlConfig.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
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
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace sherpa_onnx {
namespace {

std::mutex& StateMutex() {
  static std::mutex m;
  return m;
}

std::string& CacheRootStorage() {
  static std::string root;
  return root;
}

struct OsVersion {
  int major = 0;
  int minor = 0;
  /** Product version and build, e.g. "16.0.2" / "20A380" ("" off Apple). */
  std::string product;
  std::string build;
};

OsVersion ReadOsVersion() {
  OsVersion v;
#if defined(__APPLE__)
  char buf[64] = {0};
  size_t len = sizeof(buf);
  if (sysctlbyname("kern.osproductversion", buf, &len, nullptr, 0) == 0) {
    std::sscanf(buf, "%d.%d", &v.major, &v.minor);
    v.product = buf;
  }
  char build[64] = {0};
  len = sizeof(build);
  if (sysctlbyname("kern.osversion", build, &len, nullptr, 0) == 0) v.build = build;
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

uint64_t Fnv1a(uint64_t h, std::string_view s) {
  for (unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ULL;
  }
  return h;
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

bool CoreMlWriteFileAtomically(const std::string& path, const std::string& content) {
  static std::atomic<uint64_t> counter{0};
  // Unique per process and call: concurrent writers never share a temp file.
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

void SetCoreMlCacheRoot(const std::string& dir) {
  std::lock_guard<std::mutex> lock(StateMutex());
  CacheRootStorage() = dir;
}

std::string CoreMlCacheRoot() {
  std::lock_guard<std::mutex> lock(StateMutex());
  return CacheRootStorage();
}

void SetCoreMlOsVersionForTesting(int major, int minor, const std::string& build) {
  std::lock_guard<std::mutex> lock(StateMutex());
  OsVersionStorage() =
      OsVersion{major, minor, std::to_string(major) + "." + std::to_string(minor), build};
}

std::string& RuntimeIdentityStorage() {
  static std::string id;
  return id;
}

void SetCoreMlRuntimeIdentity(const std::string& identity) {
  std::lock_guard<std::mutex> lock(StateMutex());
  RuntimeIdentityStorage() = identity;
}

std::string CoreMlRuntimeIdentity() {
  std::lock_guard<std::mutex> lock(StateMutex());
  return RuntimeIdentityStorage();
}

std::string CoreMlOsIdentity() {
  std::lock_guard<std::mutex> lock(StateMutex());
  const OsVersion& v = OsVersionStorage();
  return v.product + " (" + v.build + ")";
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
  const std::string path = Trim(s.substr(colon + 1));
  OrtOptionMap all;
  if (path.empty() || !ReadConfigFile(path, &all)) {
    req.error = "Failed to open provider config file: " + path;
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

std::vector<std::string> CollectModelFiles(const std::vector<std::string>& paths) {
  std::set<std::string> out;
  for (const std::string& p : paths) {
    if (p.empty()) continue;
    std::error_code ec;
    if (fs::is_regular_file(p, ec)) {
      out.insert(p);
      continue;
    }
    if (!fs::is_directory(p, ec)) continue;
    fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (it.depth() > 1) {
        it.disable_recursion_pending();
        continue;
      }
      std::error_code fec;
      if (it->is_regular_file(fec) && it->path().extension() == ".onnx") {
        out.insert(it->path().string());
      }
    }
  }
  return {out.begin(), out.end()};
}

std::string CoreMlFingerprint(const std::vector<std::string>& model_files,
                              const OrtOptionMap& options, const std::string& ort_version) {
  uint64_t h = 1469598103934665603ULL;
  h = Fnv1a(h, "ort=");
  h = Fnv1a(h, ort_version);
  for (const std::string& f : model_files) {
    std::error_code ec;
    const auto size = fs::file_size(f, ec);
    const auto mtime = fs::last_write_time(f, ec);
    // file_time_type's rep is __int128 on some platforms.
    const long long ticks = ec ? 0 : static_cast<long long>(mtime.time_since_epoch().count());
    std::ostringstream os;
    os << "|file=" << f << "|size=" << (ec ? 0 : size) << "|mtime=" << ticks;
    h = Fnv1a(h, os.str());
  }
  for (const auto& kv : options) {
    if (kv.first == kCoreMlCacheDirectory) continue;
    h = Fnv1a(h, "|" + kv.first + "=" + kv.second);
  }
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
  return buf;
}

std::string OrtVersionString() {
#if defined(ORT_API_VERSION)
  const OrtApiBase* base = OrtGetApiBase();
  if (base != nullptr && base->GetVersionString != nullptr) {
    const char* v = base->GetVersionString();
    return v != nullptr ? v : "";
  }
#endif
  return "";
}

OrtOptionMap BuildCoreMlOptions(const OrtOptionMap& caller_ep_options,
                                const std::vector<std::string>& model_paths) {
  OrtOptionMap options = caller_ep_options;
  const int os_major = CoreMlOsMajor();
  // ML Program needs Core ML 5 (iOS 15), but on iOS 16 Core ML aborts the process while it
  // loads some ML Programs (MPSGraph), which no fallback can catch. So iOS < 17 starts with
  // NeuralNetwork; iOS 17+ (and unknown hosts, 0) start with ML Program. A caller's
  // ModelFormat wins.
  const bool ml_program_first = os_major == 0 || os_major >= kCoreMlMlProgramFirstOsMajor;
  options.emplace(kCoreMlModelFormat,
                  ml_program_first ? kCoreMlMlProgram : kCoreMlNeuralNetwork);
  options.emplace(kCoreMlComputeUnits, "ALL");
  auto cu = options.find(kCoreMlComputeUnits);
  if (cu->second == "CPUAndNeuralEngine" && os_major != 0 && os_major < 16) {
    OrtProviderLog("CoreML MLComputeUnits=CPUAndNeuralEngine needs iOS 16 (this is %d). Use ALL",
                   os_major);
    cu->second = "ALL";
  }
  if (options.find(kCoreMlCacheDirectory) == options.end()) {
    const std::string root = CoreMlCacheRoot();
    const std::vector<std::string> files = CollectModelFiles(model_paths);
    if (!root.empty() && !files.empty()) {
      const std::string dir = root + "/" + CoreMlFingerprint(files, options, OrtVersionString());
      std::error_code ec;
      fs::create_directories(dir, ec);
      if (ec) {
        OrtProviderLog("CoreML cache directory %s: %s. Compiled models are not cached", dir.c_str(),
                       ec.message().c_str());
      } else {
        options[kCoreMlCacheDirectory] = dir;
      }
    }
  }
  return options;
}

std::string WriteCoreMlProviderConfig(const OrtOptionMap& session_keys,
                                      const OrtOptionMap& options) {
  std::ostringstream content;
  content << "# Written by react-native-sherpa-onnx for the CoreML execution provider.\n";
  for (const auto& kv : session_keys) content << kv.first << "=" << kv.second << "\n";
  for (const auto& kv : options) content << kv.first << "=" << kv.second << "\n";
  const std::string text = content.str();
  auto cache = options.find(kCoreMlCacheDirectory);
  std::string dir = cache != options.end() ? cache->second : std::string();
  std::error_code ec;
  if (dir.empty()) {
    dir = (fs::temp_directory_path(ec) / "sherpa-onnx-coreml").string();
  }
  fs::create_directories(dir, ec);
  // One file per content: engines built at the same time never share a half-written file.
  char name[64];
  std::snprintf(name, sizeof(name), "/provider-%016llx.config",
                static_cast<unsigned long long>(Fnv1a(1469598103934665603ULL, text)));
  const std::string file = dir + name;
  if (!CoreMlWriteFileAtomically(file, text)) {
    OrtProviderLog("Failed to write the CoreML provider config %s", file.c_str());
    return "";
  }
  return file;
}

CoreMlCacheSummary SummarizeCoreMlCache(const std::string& dir) {
  CoreMlCacheSummary s;
  std::error_code ec;
  if (dir.empty() || !fs::is_directory(dir, ec)) return s;
  // <dir>/<cache key>/<n>_{static|dynamic}_{mlprogram|nn}/[model/]compiled_model.mlmodelc
  for (fs::directory_iterator key(dir, ec), end; !ec && key != end; key.increment(ec)) {
    std::error_code kec;
    if (!key->is_directory(kec)) continue;
    bool any = false;
    for (fs::directory_iterator part(key->path(), kec), pend; !kec && part != pend;
         part.increment(kec)) {
      std::error_code pec;
      if (!part->is_directory(pec)) continue;
      const std::string name = part->path().filename().string();
      const bool mlp = name.size() > 10 && name.compare(name.size() - 10, 10, "_mlprogram") == 0;
      const bool nn = name.size() > 3 && name.compare(name.size() - 3, 3, "_nn") == 0;
      if (!mlp && !nn) continue;
      any = true;
      const bool compiled = fs::exists(part->path() / "compiled_model.mlmodelc", pec) ||
                            fs::exists(part->path() / "model" / "compiled_model.mlmodelc", pec);
      if (mlp && compiled) ++s.ml_program;
      if (mlp && !compiled) ++s.ml_program_failed;
      if (nn && compiled) ++s.neural_network;
    }
    if (any) ++s.sessions;
  }
  return s;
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
