#include "ort/QnnRuntime.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>

#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <vector>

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

// Libraries loaded for the rest of the process, by the name they were asked for. Never dlclosed.
std::mutex g_lib_mutex;
std::map<std::string, void*> g_libs;

void* PinLibrary(const std::string& name, std::string* error) {
  std::lock_guard<std::mutex> lock(g_lib_mutex);
  auto it = g_libs.find(name);
  if (it != g_libs.end()) return it->second;
  void* handle = dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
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
std::mutex g_sim_mutex;
std::string g_sim_stage;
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

}  // namespace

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
    p.ok = sim == "ok";
    p.reason = sim;
    p.message = p.ok ? "simulated" : "simulated failure";
    if (p.ok) p.build_id = "simulated";
    return p;
  }

  std::lock_guard<std::mutex> lock(g_probe_mutex);
  std::string error;
  void* lib = PinLibrary(options.backend_library, &error);
  if (!lib) return Fail("library_missing", options.backend_library + " cannot be loaded: " + error);

  auto get_providers = reinterpret_cast<GetProvidersFn>(dlsym(lib, "QnnInterface_getProviders"));
  if (!get_providers) {
    return Fail("symbol_missing", options.backend_library + " has no QnnInterface_getProviders");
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
    r.ok = sim == "ok";
    r.reason = r.ok ? "ok" : "library_missing";
    r.message = "simulated";
    r.backend_loaded = r.ok;
    r.system_loaded = r.ok;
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
  r.backend_loaded = PinLibrary(options.backend_library, &error) != nullptr;
  std::string system_error;
  r.system_loaded = PinLibrary(options.system_library, &system_error) != nullptr;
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
  return r;
}

bool SetQnnRuntimeSimulation(const std::string& stage) {
#ifdef SHERPAONNX_QNN_SIMULATION
  std::lock_guard<std::mutex> lock(g_sim_mutex);
  g_sim_stage = stage;
  return true;
#else
  (void)stage;
  return false;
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
}  // namespace
}  // namespace sherpa_onnx
#endif
