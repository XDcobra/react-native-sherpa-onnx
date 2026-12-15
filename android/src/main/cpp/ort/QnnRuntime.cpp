#include "ort/QnnRuntime.h"

#include <dlfcn.h>
#include <atomic>
#include <cctype>
#include <optional>
#include <stdint.h>
#include <stdlib.h>

#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "ort/CoreMlConfig.h"

#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace sherpa_onnx {

namespace {

void LogInfo(const char* fmt, const std::string& a) {
#if defined(__ANDROID__)
  __android_log_print(ANDROID_LOG_INFO, "SherpaOnnx", fmt, a.c_str());
#else
  (void)fmt;
  (void)a;
#endif
}

std::string JsonString(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out + "\"";
}

// Libraries loaded for the rest of the process, by the name they were asked for. Never dlclosed
// here, and loaded with RTLD_NODELETE: ONNX Runtime's QNN EP dlcloses libQnnHtp.so once more than
// it opened it when its interface check fails, which would otherwise unload the library under
// this handle (dlsym then fails with "invalid handle"). The flag is set by the dlopen that loads
// the image: it holds when the SDK is the first to load the library (every SDK path goes through
// PinQnnLibrary before an engine is created), not when another party mapped it earlier without
// the flag. The simulation (debug builds) answers without loading or pinning any library.
// The cached handle is the one reference the SDK holds; PinQnnLibrary hands it out again for every
// later request of the same name instead of opening the library a second time.
std::mutex g_lib_mutex;
std::map<std::string, void*> g_libs;

// Qnn_SocModel_t ids of QnnTypes.h (QAIRT 2.40 and 2.43.1); HTP generation per upstream
// scripts/qnn/device_info.py. The QNN_QAIRT_HEADERS block at the end checks the ids.
constexpr QnnSoc kQnnSocs[] = {
    {"SM8350", 30, "V68"},  {"SM8450", 36, "V69"}, {"SA8295", 39, "V68"},  {"SM8475", 42, "V69"},
    {"SM8550", 43, "V73"},  {"SA8255", 52, "V73"}, {"SM8650", 57, "V75"},  {"SM8750", 69, "V79"},
    {"QCS9100", 77, "V73"}, {"SM8850", 87, "V81"},
};

// ---- The part of the QNN interface table this file uses -------------------------------------
// Layout of QnnInterface_t and of the v2.x implementation table from QAIRT 2.43.1 (QnnInterface.h):
// the table only grows between versions, so the prefix up to deviceFree is the same in every 2.x
// runtime. The headers are Qualcomm's and are not part of this repository; only the function
// pointer positions are repeated here. Handles are opaque pointers.
struct ApiVersion {
  uint32_t core_major, core_minor, core_patch;
  uint32_t backend_major, backend_minor, backend_patch;
};

using ErrorHandle = uint64_t;  // Qnn_ErrorHandle_t; 0 is success
using BackendCreateFn = ErrorHandle (*)(void* logger, const void** config, void** backend);
using BackendGetBuildIdFn = ErrorHandle (*)(const char** id);
using BackendFreeFn = ErrorHandle (*)(void* backend);
using DeviceCreateFn = ErrorHandle (*)(void* logger, const void** config, void** device);
using DeviceFreeFn = ErrorHandle (*)(void* device);

struct InterfaceV2Prefix {
  void* propertyHasCapability;
  BackendCreateFn backendCreate;
  void* backendSetConfig;
  void* backendGetApiVersion;
  BackendGetBuildIdFn backendGetBuildId;
  void* backendRegisterOpPackage;
  void* backendGetSupportedOperations;
  void* backendValidateOpConfig;
  BackendFreeFn backendFree;
  void* contextCreate;
  void* contextSetConfig;
  void* contextGetBinarySize;
  void* contextGetBinary;
  void* contextCreateFromBinary;
  void* contextFree;
  void* graphCreate;
  void* graphCreateSubgraph;
  void* graphSetConfig;
  void* graphAddNode;
  void* graphFinalize;
  void* graphRetrieve;
  void* graphExecute;
  void* graphExecuteAsync;
  void* tensorCreateContextTensor;
  void* tensorCreateGraphTensor;
  void* logCreate;
  void* logSetLogLevel;
  void* logFree;
  void* profileCreate;
  void* profileSetConfig;
  void* profileGetEvents;
  void* profileGetSubEvents;
  void* profileGetEventData;
  void* profileGetExtendedEventData;
  void* profileFree;
  void* memRegister;
  void* memDeRegister;
  void* deviceGetPlatformInfo;
  void* deviceFreePlatformInfo;
  void* deviceGetInfrastructure;
  DeviceCreateFn deviceCreate;
  void* deviceSetConfig;
  void* deviceGetInfo;
  DeviceFreeFn deviceFree;
};

struct InterfaceProvider {  // QnnInterface_t
  uint32_t backend_id;
  const char* provider_name;
  ApiVersion api_version;
  InterfaceV2Prefix v2;
};

using GetProvidersFn = ErrorHandle (*)(const InterfaceProvider*** providers, uint32_t* count);

// A core API minor this far below QAIRT 2.43.1's 2.32 is never one a 2.40+ context binary needs;
// older tables may be shorter than the prefix above, so they are not read.
constexpr uint32_t kMinCoreApiMinor = 24;

bool IsPrepareFailure(std::string_view reason) {
  return reason == "library_missing" || reason == "system_library_missing" ||
         reason == "adsp_path_failed";
}

bool IsProbeFailure(std::string_view reason) {
  return reason == "library_missing" || reason == "symbol_missing" || reason == "no_provider" ||
         reason == "backend_create_failed" || reason == "device_create_failed";
}

// The simulation is debug-only, the same rule as ort/OomInjection.h: never in a release build
// (CMake defines SHERPAONNX_RELEASE_BUILD for those, and NDEBUG is set), on iOS only with DEBUG.
#if !defined(NDEBUG) && (defined(__ANDROID__) || (defined(__APPLE__) && defined(DEBUG)) || \
                         defined(SHERPAONNX_QNN_SIMULATION_HOST_TEST))
#define SHERPAONNX_QNN_SIMULATION 1
#endif

#if defined(SHERPAONNX_QNN_SIMULATION) && defined(SHERPAONNX_RELEASE_BUILD)
#error "The QNN simulation must not be compiled into a release build (NDEBUG is not defined)"
#endif

#ifdef SHERPAONNX_QNN_SIMULATION
bool IsRuntimeSimulationValue(std::string_view value) {
  return value == "ok" || IsPrepareFailure(value) || IsProbeFailure(value);
}

std::mutex g_sim_mutex;
std::string g_sim_stage;
// The simulated device (SetQnnSimulation); unset fields keep the device's values.
struct DeviceSimulation {
  bool set = false;
  std::optional<std::string> manufacturer;
  std::optional<std::string> soc;
  std::optional<int> api;
};
DeviceSimulation g_sim_device;
#endif

std::string SimulationStage() {
#ifdef SHERPAONNX_QNN_SIMULATION
  std::lock_guard<std::mutex> lock(g_sim_mutex);
  return g_sim_stage;
#else
  return std::string();
#endif
}

std::mutex g_probe_mutex;
// getenv/setenv of ADSP_LIBRARY_PATH are one read-modify-write: not interleaved with each other.
std::mutex g_env_mutex;

QnnRuntimeProbe Fail(const char* reason, const std::string& message) {
  QnnRuntimeProbe p;
  p.ok = false;
  p.reason = reason;
  p.message = message;
  return p;
}

std::string Trimmed(std::string_view raw) {
  std::size_t b = 0;
  std::size_t e = raw.size();
  while (b < e && std::isspace(static_cast<unsigned char>(raw[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(raw[e - 1]))) --e;
  return std::string(raw.substr(b, e - b));
}

std::string JsonStringOrNull(const std::string& s) { return s.empty() ? "null" : JsonString(s); }

const char* PlatformJsonName(HostPlatform p) {
  switch (p) {
    case HostPlatform::kAndroid: return "android";
    case HostPlatform::kIos: return "ios";
    case HostPlatform::kMacos: return "macos";
    default: return "other";
  }
}

}  // namespace

void* PinQnnLibrary(const std::string& name, std::string* error) {
  std::lock_guard<std::mutex> lock(g_lib_mutex);
  auto it = g_libs.find(name);
  if (it != g_libs.end()) return it->second;
  void* handle = dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
  if (!handle) {
    if (error) {
      const char* e = dlerror();
      *error = e ? e : "dlopen failed";
    }
    return nullptr;  // not cached: the app may add the library later
  }
  g_libs[name] = handle;
  return handle;
}

namespace {
std::mutex g_names_mutex;
std::string g_backend_name;
std::string g_system_name;
std::atomic<bool> g_prepared{false};
}  // namespace

std::string QnnBackendLibrary() {
  std::lock_guard<std::mutex> lock(g_names_mutex);
  return g_backend_name.empty() ? kQnnBackendLibrary : g_backend_name;
}

std::string QnnSystemLibrary() {
  std::lock_guard<std::mutex> lock(g_names_mutex);
  return g_system_name.empty() ? kQnnSystemLibrary : g_system_name;
}

void SetQnnLibrariesForTesting(const std::string& backend, const std::string& system) {
  std::lock_guard<std::mutex> lock(g_names_mutex);
  g_backend_name = backend;
  g_system_name = system;
}

bool PinQnnEngineLibraries(std::string* error) {
  for (const std::string& name : {QnnBackendLibrary(), QnnSystemLibrary()}) {
    std::string e;
    if (!PinQnnLibrary(name, &e)) {
      if (error) *error = name + " cannot be loaded: " + e;
      return false;
    }
  }
  return true;
}

bool QnnRuntimePrepared() { return g_prepared.load(); }

const QnnSoc* QnnSocTable(std::size_t* count) {
  if (count) *count = sizeof(kQnnSocs) / sizeof(kQnnSocs[0]);
  return kQnnSocs;
}

const QnnSoc* FindQnnSocById(uint32_t id) {
  for (const QnnSoc& s : kQnnSocs) {
    if (s.id == id) return &s;
  }
  return nullptr;
}

const QnnSoc* FindQnnSocByName(std::string_view name) {
  for (const QnnSoc& s : kQnnSocs) {
    if (name == s.name) return &s;
  }
  return nullptr;
}

std::string NormalizeQnnSocModel(std::string_view raw) {
  std::string s = Trimmed(raw);
  for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  std::size_t prefix = 0;
  if (s.rfind("QCS", 0) == 0) {
    prefix = 3;
  } else if (s.rfind("SM", 0) == 0 || s.rfind("SA", 0) == 0) {
    prefix = 2;
  } else {
    return "";
  }
  if (s.size() < prefix + 4) return "";
  for (std::size_t i = prefix; i < prefix + 4; ++i) {
    if (!std::isdigit(static_cast<unsigned char>(s[i]))) return "";
  }
  // An optional variant: one separator (-, _ or a space), then one to three letters or digits.
  std::string_view rest(s.data() + prefix + 4, s.size() - prefix - 4);
  if (!rest.empty()) {
    if (rest[0] == '-' || rest[0] == '_' || rest[0] == ' ') rest.remove_prefix(1);
    if (rest.empty() || rest.size() > 3) return "";
    for (char c : rest) {
      if (!std::isalnum(static_cast<unsigned char>(c))) return "";
    }
  }
  return s.substr(0, prefix + 4);
}

bool IsQualcommSocManufacturer(std::string_view raw) {
  std::string v = Trimmed(raw);
  for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return v == "qti" || v.find("qualcomm") != std::string::npos;
}

std::string QnnSocOfDevice(std::string_view manufacturer, std::string_view model) {
  if (!IsQualcommSocManufacturer(manufacturer)) return "";
  const QnnSoc* soc = FindQnnSocByName(NormalizeQnnSocModel(model));
  return soc ? soc->name : "";
}

std::string QnnDeviceReason(const HostFacts& f) {
  if (f.platform != HostPlatform::kAndroid) return "platform";
  if (f.soc_model.empty() || f.soc_manufacturer.empty()) return "soc_unknown";
  if (!IsQualcommSocManufacturer(f.soc_manufacturer)) return "not_qualcomm";
  if (f.soc.empty() || !FindQnnSocByName(f.soc)) return "unsupported_soc";
  return "ok";
}

std::string QnnDeviceFactsJson() {
  const HostFacts f = CurrentHostFacts();
  const QnnSoc* soc = f.soc.empty() ? nullptr : FindQnnSocByName(f.soc);
  std::string out = "{\"platform\":";
  out += JsonString(PlatformJsonName(f.platform));
  out += ",\"androidApi\":" + std::to_string(f.platform == HostPlatform::kAndroid ? f.android_api : 0);
  out += ",\"socManufacturer\":" + JsonStringOrNull(f.soc_manufacturer);
  out += ",\"socModel\":" + JsonStringOrNull(f.soc_model);
  out += ",\"soc\":" + JsonStringOrNull(f.soc);
  out += ",\"htpArch\":" + (soc ? JsonString(soc->htp_arch) : std::string("null"));
  out += std::string(",\"isQualcomm\":") + (IsQualcommSocManufacturer(f.soc_manufacturer) ? "true" : "false");
  out += ",\"reason\":" + JsonString(QnnDeviceReason(f));
  out += std::string(",\"simulated\":") + (f.simulated ? "true" : "false");
  return out + "}";
}

std::string QnnRuntimeProbe::ToJson() const {
  std::string out = "{\"ok\":";
  out += ok ? "true" : "false";
  out += ",\"reason\":" + JsonString(reason);
  if (!message.empty()) out += ",\"message\":" + JsonString(message);
  if (!build_id.empty()) out += ",\"buildId\":" + JsonString(build_id);
  out += ",\"simulated\":";
  out += simulated ? "true" : "false";
  return out + "}";
}

std::string QnnPrepareResult::ToJson() const {
  std::string out = "{\"ok\":";
  out += ok ? "true" : "false";
  out += ",\"reason\":" + JsonString(reason);
  if (!message.empty()) out += ",\"message\":" + JsonString(message);
  out += ",\"adspLibraryPath\":" + JsonString(adsp_library_path);
  out += std::string(",\"backendLoaded\":") + (backend_loaded ? "true" : "false");
  out += std::string(",\"systemLoaded\":") + (system_loaded ? "true" : "false");
  out += std::string(",\"simulated\":") + (simulated ? "true" : "false");
  return out + "}";
}

QnnRuntimeProbe ProbeQnnRuntime(const QnnRuntimeOptions& options) {
  const std::string sim = SimulationStage();
  if (!sim.empty()) {
    QnnRuntimeProbe p;
    p.simulated = true;
    p.ok = !IsProbeFailure(sim);
    p.reason = p.ok ? "ok" : sim;
    p.message = p.ok ? "simulated" : "simulated failure";
    if (p.ok) p.build_id = "simulated";
    return p;
  }

  std::lock_guard<std::mutex> lock(g_probe_mutex);
  std::string error;
  void* lib = PinQnnLibrary(options.backend_library, &error);
  if (!lib) return Fail("library_missing", options.backend_library + " cannot be loaded: " + error);

  dlerror();  // clear a stale error: the one read below belongs to this lookup
  auto get_providers = reinterpret_cast<GetProvidersFn>(dlsym(lib, "QnnInterface_getProviders"));
  if (!get_providers) {
    const char* e = dlerror();
    return Fail("symbol_missing", options.backend_library + " has no QnnInterface_getProviders" +
                                      (e ? std::string(" (") + e + ")" : std::string()));
  }

  const InterfaceProvider** providers = nullptr;
  uint32_t count = 0;
  const ErrorHandle perr = get_providers(&providers, &count);
  if (perr != 0 || providers == nullptr || count == 0) {
    return Fail("no_provider", "QnnInterface_getProviders returned error " + std::to_string(perr) + " and " +
                                   std::to_string(count) + " providers");
  }
  const InterfaceProvider* provider = nullptr;
  for (uint32_t i = 0; i < count; ++i) {
    const InterfaceProvider* c = providers[i];
    if (c && c->api_version.core_major == 2 && c->api_version.core_minor >= kMinCoreApiMinor) {
      provider = c;
      break;
    }
  }
  if (!provider) return Fail("no_provider", "no QNN interface of core API 2." + std::to_string(kMinCoreApiMinor) + " or newer");
  const InterfaceV2Prefix& v = provider->v2;
  if (!v.backendCreate || !v.backendFree || !v.deviceCreate || !v.deviceFree) {
    return Fail("no_provider", "the QNN interface lacks backend or device functions");
  }

  void* backend = nullptr;
  const ErrorHandle berr = v.backendCreate(nullptr, nullptr, &backend);
  if (berr != 0 || backend == nullptr) {
    return Fail("backend_create_failed", "QnnBackend_create failed with error " + std::to_string(berr));
  }
  void* device = nullptr;
  const ErrorHandle derr = v.deviceCreate(nullptr, nullptr, &device);
  QnnRuntimeProbe result;
  if (derr != 0 || device == nullptr) {
    v.backendFree(backend);
    return Fail("device_create_failed",
                "QnnDevice_create failed with error " + std::to_string(derr) +
                    " (1008 means the DSP library libQnnHtpV<nn>Skel.so was not found: set ADSP_LIBRARY_PATH "
                    "with prepareQnnRuntime and ship the Skel of this device's HTP generation)");
  }
  if (v.backendGetBuildId) {
    const char* id = nullptr;
    if (v.backendGetBuildId(&id) == 0 && id) result.build_id = id;
  }
  v.deviceFree(device);
  v.backendFree(backend);
  result.ok = true;
  result.reason = "ok";
  return result;
}

namespace {
std::vector<std::string> SplitEntries(const std::string& s) {
  std::vector<std::string> out;
  size_t pos = 0;
  while (pos <= s.size()) {
    size_t end = s.find(';', pos);
    if (end == std::string::npos) end = s.size();
    if (end > pos) out.push_back(s.substr(pos, end - pos));
    pos = end + 1;
  }
  return out;
}
}  // namespace

std::string ComposeAdspLibraryPath(const std::string& skel_dir, const std::string& native_library_dir,
                                   const char* existing) {
  std::vector<std::string> old_entries = SplitEntries(existing ? existing : "");
  if (old_entries.empty()) {
    old_entries = {"/odm/lib/rfsa/adsp", "/vendor/lib/rfsa/adsp", "/system/lib/rfsa/adsp",
                   "/system/vendor/lib/rfsa/adsp", "/dsp"};
  }
  std::vector<std::string> out;
  auto add = [&](const std::string& dir) {
    if (dir.empty()) return;
    for (const std::string& e : out) {
      if (e == dir) return;
    }
    for (const std::string& e : old_entries) {
      if (e == dir) return;  // already in the path: it keeps its place
    }
    out.push_back(dir);
  };
  add(skel_dir);
  add(native_library_dir);
  out.insert(out.end(), old_entries.begin(), old_entries.end());
  std::string joined;
  for (const std::string& e : out) {
    if (!joined.empty()) joined += ";";
    joined += e;
  }
  return joined;
}

QnnPrepareResult PrepareQnnRuntime(const QnnPrepareOptions& options) {
  QnnPrepareResult r;
  const std::string sim = SimulationStage();
  if (!sim.empty()) {
    r.simulated = true;
    r.ok = !IsPrepareFailure(sim);
    r.reason = r.ok ? "ok" : sim;
    r.message = "simulated";
    r.backend_loaded = r.ok || sim == "system_library_missing";
    r.system_loaded = r.ok;
    // A simulated success counts as a prepared process, like a real one (QnnRuntimePrepared).
    if (r.ok) g_prepared.store(true);
    return r;
  }

  std::string path;
  {
    std::lock_guard<std::mutex> lock(g_env_mutex);
    path = ComposeAdspLibraryPath(options.skel_dir, options.native_library_dir, getenv("ADSP_LIBRARY_PATH"));
    if (setenv("ADSP_LIBRARY_PATH", path.c_str(), 1) != 0) {
      r.reason = "adsp_path_failed";
      r.message = "ADSP_LIBRARY_PATH could not be set";
      return r;
    }
  }
  r.adsp_library_path = path;
  LogInfo("QNN: ADSP_LIBRARY_PATH=%s", path);

  std::string error;
  r.backend_loaded = PinQnnLibrary(options.backend_library, &error) != nullptr;
  std::string system_error;
  r.system_loaded = PinQnnLibrary(options.system_library, &system_error) != nullptr;
  if (!r.backend_loaded) {
    r.reason = "library_missing";
    r.message = options.backend_library + " cannot be loaded: " + error;
    return r;
  }
  if (!r.system_loaded) {
    r.reason = "system_library_missing";
    r.message = options.system_library + " cannot be loaded: " + system_error;
    return r;
  }
  r.ok = true;
  r.reason = "ok";
  g_prepared.store(true);
  return r;
}

bool SetQnnRuntimeSimulation(const std::string& stage) {
#ifdef SHERPAONNX_QNN_SIMULATION
  if (!stage.empty() && !IsRuntimeSimulationValue(stage)) return false;
  std::lock_guard<std::mutex> lock(g_sim_mutex);
  g_sim_stage = stage;
  return true;
#else
  (void)stage;
  return false;
#endif
}

namespace {
bool SimulationValueOk(const std::string& v) {
  if (v.empty() || v.size() > 32) return false;
  for (unsigned char c : v) {
    if (!std::isalnum(c) && c != '_' && c != '-' && c != ' ' && c != '.') return false;
  }
  return true;
}
}  // namespace

bool SetQnnSimulation(const std::string& spec, std::string* error) {
  if (error) error->clear();
#ifdef SHERPAONNX_QNN_SIMULATION
  DeviceSimulation device;
  std::string runtime;
  std::size_t pos = 0;
  const std::string text = Trimmed(spec);
  while (pos <= text.size() && !text.empty()) {
    std::size_t end = text.find(';', pos);
    if (end == std::string::npos) end = text.size();
    const std::string part = Trimmed(std::string_view(text).substr(pos, end - pos));
    pos = end + 1;
    if (part.empty()) continue;
    const std::size_t eq = part.find('=');
    if (eq == std::string::npos || eq == 0) {
      if (error) *error = "Bad QNN simulation entry '" + part + "' (expected key=value)";
      return false;
    }
    std::string key = Trimmed(std::string_view(part).substr(0, eq));
    for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const std::string value = Trimmed(std::string_view(part).substr(eq + 1));
    if (key == "soc" || key == "manufacturer") {
      if (!SimulationValueOk(value)) {
        if (error) *error = "Bad " + key + " '" + value + "'";
        return false;
      }
      (key == "soc" ? device.soc : device.manufacturer) = value;
    } else if (key == "api") {
      char* e = nullptr;
      const long v = std::strtol(value.c_str(), &e, 10);
      if (value.empty() || *e != '\0' || v < 1 || v > 1000) {
        if (error) *error = "Bad api '" + value + "'";
        return false;
      }
      device.api = static_cast<int>(v);
    } else if (key == "runtime") {
      if (!IsRuntimeSimulationValue(value)) {
        if (error) *error = "Bad runtime '" + value + "'";
        return false;
      }
      runtime = value;
    } else {
      if (error) *error = "Unknown QNN simulation key '" + key + "'";
      return false;
    }
  }
  device.set = !text.empty();
  {
    std::lock_guard<std::mutex> lock(g_sim_mutex);
    g_sim_device = device;
    g_sim_stage = runtime;
  }
  return true;
#else
  (void)spec;
  return false;
#endif
}

std::string QnnSimulationSpec() {
#ifdef SHERPAONNX_QNN_SIMULATION
  std::lock_guard<std::mutex> lock(g_sim_mutex);
  if (!g_sim_device.set && g_sim_stage.empty()) return "";
  std::vector<std::string> parts;
  if (g_sim_device.soc) parts.push_back("soc=" + *g_sim_device.soc);
  if (g_sim_device.manufacturer) parts.push_back("manufacturer=" + *g_sim_device.manufacturer);
  if (g_sim_device.api) parts.push_back("api=" + std::to_string(*g_sim_device.api));
  if (!g_sim_stage.empty()) parts.push_back("runtime=" + g_sim_stage);
  std::string out;
  for (const std::string& p : parts) {
    if (!out.empty()) out += ";";
    out += p;
  }
  return out;
#else
  return "";
#endif
}

void ApplyQnnDeviceSimulation(HostFacts* facts) {
#ifdef SHERPAONNX_QNN_SIMULATION
  DeviceSimulation sim;
  {
    std::lock_guard<std::mutex> lock(g_sim_mutex);
    sim = g_sim_device;
  }
  if (!sim.set || facts == nullptr) return;
  // The SoC fields exist only from API 31: a simulated API below that hides the real ones too.
  const int api = sim.api.value_or(facts->android_api);
  const bool keep_real = api >= 31;
  facts->android_api = api;
  facts->soc_manufacturer = sim.manufacturer ? *sim.manufacturer : keep_real ? facts->soc_manufacturer : "";
  facts->soc_model = sim.soc ? *sim.soc : keep_real ? facts->soc_model : "";
  facts->simulated = true;
#else
  (void)facts;
#endif
}

}  // namespace sherpa_onnx

// Optional layout check against the real headers: -DQNN_QAIRT_HEADERS and the QAIRT include/QNN
// directory (test/cpp: -DSHERPA_ONNX_HOST_QAIRT_INCLUDE=...). Not built otherwise.
#ifdef QNN_QAIRT_HEADERS
#include <cstddef>

#include "QnnInterface.h"
namespace sherpa_onnx {
namespace {
static_assert(offsetof(InterfaceProvider, provider_name) == offsetof(QnnInterface_t, providerName), "providerName");
static_assert(offsetof(InterfaceProvider, api_version) == offsetof(QnnInterface_t, apiVersion), "apiVersion");
static_assert(offsetof(InterfaceProvider, v2) == offsetof(QnnInterface_t, QNN_INTERFACE_VER_NAME), "table");
#define SHERPAONNX_ASSERT_QNN_OFFSET(field) \
  static_assert(offsetof(InterfaceV2Prefix, field) == offsetof(QNN_INTERFACE_VER_TYPE, field), #field)
SHERPAONNX_ASSERT_QNN_OFFSET(backendCreate);
SHERPAONNX_ASSERT_QNN_OFFSET(backendGetBuildId);
SHERPAONNX_ASSERT_QNN_OFFSET(backendFree);
SHERPAONNX_ASSERT_QNN_OFFSET(deviceCreate);
SHERPAONNX_ASSERT_QNN_OFFSET(deviceFree);
#undef SHERPAONNX_ASSERT_QNN_OFFSET
// The SoC table against Qnn_SocModel_t, entry by entry (the order of kQnnSocs).
static_assert(kQnnSocs[0].id == QNN_SOC_MODEL_SM8350, "SM8350");
static_assert(kQnnSocs[1].id == QNN_SOC_MODEL_SM8450, "SM8450");
static_assert(kQnnSocs[2].id == QNN_SOC_MODEL_SA8295, "SA8295");
static_assert(kQnnSocs[3].id == QNN_SOC_MODEL_SM8475, "SM8475");
static_assert(kQnnSocs[4].id == QNN_SOC_MODEL_SM8550, "SM8550");
static_assert(kQnnSocs[5].id == QNN_SOC_MODEL_SA8255, "SA8255");
static_assert(kQnnSocs[6].id == QNN_SOC_MODEL_SM8650, "SM8650");
static_assert(kQnnSocs[7].id == QNN_SOC_MODEL_SM8750, "SM8750");
static_assert(kQnnSocs[8].id == QNN_SOC_MODEL_QCS9100, "QCS9100");
static_assert(kQnnSocs[9].id == QNN_SOC_MODEL_SM8850, "SM8850");
static_assert(sizeof(kQnnSocs) / sizeof(kQnnSocs[0]) == 10, "every entry is checked above");
}  // namespace
}  // namespace sherpa_onnx
#endif
