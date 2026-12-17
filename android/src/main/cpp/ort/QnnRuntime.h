#pragma once

// The Qualcomm QNN runtime on this device: preparing the process for it and asking, honestly,
// whether a Hexagon HTP backend can be created.
//
// libQnnHtp.so exports exactly one symbol, QnnInterface_getProviders. Everything else is reached
// through the interface table it returns, so a probe that looks up "QnnBackend_create" never
// finds it. The probe here follows the documented path (getProviders, backendCreate, deviceCreate)
// and, unlike sherpa-onnx's own QNN code, reports every failure as a value: it never exits.
//
// The Qualcomm libraries are not part of this SDK (licence). The app ships them; the SDK loads
// them by name or absolute path and keeps them loaded for the rest of the process:
// sherpa-onnx's QnnBackend dlcloses its own handle, and the libraries register thread-exit
// destructors that crash when the image is unmapped (same reason as ort/AcceleratorProbe.h).
//
// The DSP-side Skel library (libQnnHtpV<nn>Skel.so) is found by FastRPC through the environment
// variable ADSP_LIBRARY_PATH (separator ';', and the system entries must stay in it). Without it
// deviceCreate fails (QNN error 1008). PrepareQnnRuntime sets it once.
//
// Test simulation (debug builds only, like ort/OomInjection.h): SetQnnRuntimeSimulation makes the
// probe and the prepare call answer a chosen outcome without touching any library, so the code
// above them can be exercised on a phone without a Snapdragon. Never compiled into a release build.
//
// The SDK serializes preparation with native engine creation and device probes. Apps need no
// cross-engine ordering. Await successful preparation when a QNN operation needs the new paths.

#include <cstddef>
#include <cstdint>
#ifdef QNN_STUB_LIB
#include <functional>
#endif
#include <string>
#include <string_view>

namespace sherpa_onnx {

struct HostFacts;

// The library names every QNN user of the SDK loads (the prepare call, the probe, the binary-info
// reader and the engines' qnn_config). Prepare can select an app directory for both.
inline constexpr const char* kQnnBackendLibrary = "libQnnHtp.so";
inline constexpr const char* kQnnSystemLibrary = "libQnnSystem.so";

// Keep existing public reasons, but distinguish a stale name from a loader failure.
inline constexpr const char* kQnnSelectionChanged =
    "qnn_selection_changed: QNN preparation changed the library selection. Retry after preparation finishes.";

#if defined(SHERPAONNX_QNN_SIMULATION_HOST_TEST) && defined(QNN_STUB_LIB)
inline thread_local std::function<void()> onQnnPrepareLockedForTesting;
#endif

#ifdef QNN_STUB_LIB
// Host tests can pause a consumer after it reads the name and before it takes the pin lock.
inline thread_local std::function<void()> beforeQnnPinForTesting;
#endif

// The one loader of the QNN libraries: dlopen once, keep the handle for the rest of the
// process (never dlclosed; see above). A failure is not cached (the app may add the library later)
// and `error` gets dlerror(). Thread safe.
void* PinQnnLibrary(const std::string& name, std::string* error);

// The names the engines and the binary-info reader load: kQnnBackendLibrary / kQnnSystemLibrary,
// or their absolute paths in the directory selected by PrepareQnnRuntime.
std::string QnnBackendLibrary();
std::string QnnSystemLibrary();
// Test hook: reset the process selection and prepared flag. "" restores a default.
void SetQnnLibrariesForTesting(const std::string& backend, const std::string& system);

// Called under the engine or provider probe environment read lock.
// Pins both QNN libraries for an engine about to be created with them (sherpa-onnx dlcloses its
// own handles; the pin keeps the images mapped). False with `error` naming the missing library.
bool PinQnnEngineLibraries(std::string* error);

// PrepareQnnRuntime succeeded once in this process (ADSP_LIBRARY_PATH set, libraries loaded).
bool QnnRuntimePrepared();

// The SDK's one SoC table: the SoCs upstream sherpa-onnx publishes QNN model packs for, with their
// Qnn_SocModel_t id (QnnTypes.h of QAIRT; checked with static_asserts against the headers when
// QNN_QAIRT_HEADERS is defined) and their HTP generation (upstream scripts/qnn/device_info.py).
// The device facts (HostFacts::soc), the binary-info reader and the JS layer all use it.
struct QnnSoc {
  const char* name;      // "SM8650"
  uint32_t id;           // Qnn_SocModel_t
  const char* htp_arch;  // "V75"
};
const QnnSoc* QnnSocTable(std::size_t* count);
const QnnSoc* FindQnnSocById(uint32_t id);
const QnnSoc* FindQnnSocByName(std::string_view name);

// A device SoC model (ro.soc.model) as a part number: trimmed, upper case, a trailing variant such
// as "-AB" or "P" dropped ("sm8550-ab" gives "SM8550"). "" when it is not a Qualcomm part number
// (SM/SA/QCS and four digits).
std::string NormalizeQnnSocModel(std::string_view raw);

// ro.soc.manufacturer of a Qualcomm SoC ("QTI", or a value containing "qualcomm").
bool IsQualcommSocManufacturer(std::string_view raw);

// The table entry of a device: a Qualcomm manufacturer and a model in the table; "" otherwise.
std::string QnnSocOfDevice(std::string_view manufacturer, std::string_view model);

// Whether QNN can be tried on a device, from its facts, before any QNN library is touched: "ok"
// (a Qualcomm SoC of the table), "platform" (not Android), "soc_unknown" (no SoC model or
// manufacturer: Android below 12, or empty fields), "not_qualcomm", "unsupported_soc" (a Qualcomm
// part outside the table). The one judgement: getQnnDeviceInfo, getQnnSupport, probeQnnRuntime
// and prepareQnnRuntime all answer these reasons.
std::string QnnDeviceReason(const HostFacts& facts);

// The device facts of the QNN check as JSON, from CurrentHostFacts():
// {"platform","androidApi","socManufacturer","socModel","soc","htpArch","isQualcomm","reason","simulated"}
// (absent values are null; reason is QnnDeviceReason).
std::string QnnDeviceFactsJson();

struct QnnRuntimeProbe {
  bool ok = false;
  // ok | library_missing | symbol_missing | no_provider | backend_create_failed | device_create_failed
  std::string reason;
  std::string message;
  // QNN build id of the loaded runtime (e.g. "v2.43.1.260218093415_..."); empty when unknown.
  std::string build_id;
  bool simulated = false;

  std::string ToJson() const;
};

struct QnnRuntimeOptions {
  // Host test override. By default use the process selection.
  std::string backend_library;
};

// getProviders -> backendCreate -> deviceCreate -> backendGetBuildId, then everything is freed
// again (the library stays loaded). Never throws, never exits. Serialized: one probe at a time.
QnnRuntimeProbe ProbeQnnRuntime(const QnnRuntimeOptions& options = {});

struct QnnPrepareOptions {
  // Directory with the Skel libraries (the app's own, e.g. extracted from its package); may be empty.
  std::string skel_dir;
  // The app's native library directory (ApplicationInfo.nativeLibraryDir); may be empty.
  std::string native_library_dir;
  // App directory for both libraries. Also the default skel_dir. Empty reuses the
  // process selection (initially the two bare names).
  std::string lib_dir;
};

struct QnnPrepareResult {
  // The backend library is loaded and ADSP_LIBRARY_PATH is set.
  bool ok = false;
  // ok | library_missing | system_library_missing | adsp_path_failed | invalid_request
  std::string reason;
  std::string message;
  // ADSP_LIBRARY_PATH as it is now.
  std::string adsp_library_path;
  bool backend_loaded = false;
  bool system_loaded = false;
  bool simulated = false;

  std::string ToJson() const;
};

// The value of ADSP_LIBRARY_PATH: skel_dir and native_library_dir first (each once, if not empty
// and not already in it), then the existing value; the standard Android DSP directories when the
// existing value is empty. skel_first moves an existing Skel entry to the front.
std::string ComposeAdspLibraryPath(const std::string& skel_dir, const std::string& native_library_dir,
                                   const char* existing, bool skel_first = false,
                                   const std::string& previous_skel = {});

// Sets ADSP_LIBRARY_PATH (idempotent: an entry already present is not added again) and loads the
// QNN libraries for the rest of the process. A missing library is a result, not an error
// (`library_missing`, or `system_library_missing` for libQnnSystem.so).
QnnPrepareResult PrepareQnnRuntime(const QnnPrepareOptions& options);

// Debug-only: `stage` is "ok" or a failure reason from prepare or probe. "" clears.
// Returns false for an unknown value or when simulation is unavailable (release builds).
bool SetQnnRuntimeSimulation(const std::string& stage);

// Debug-only simulation of a device (test builds of the app, like SetQnnRuntimeSimulation).
// `spec` is `key=value` pairs separated by ';': `soc` (the SoC model, ro.soc.model), `manufacturer`
// (ro.soc.manufacturer), `api` (the Android API level), `runtime` ("ok" or a failure reason from
// prepare or probe, applied at the corresponding call). An absent key keeps the device's value; a
// simulated API below 31 hides the SoC fields, as on a real device. "" clears everything. The
// simulated SoC and API are the device facts every consumer reads (CurrentHostFacts(): the
// provider pre-check, QnnDeviceFactsJson()). Returns false with `error` set for a bad spec, and
// false with an empty `error` when simulation is not compiled into this build (release builds):
// nothing is set then.
bool SetQnnSimulation(const std::string& spec, std::string* error);

// The simulation in effect, as a canonical spec (soc, manufacturer, api, runtime); "" when off.
std::string QnnSimulationSpec();

// Applies the simulated device facts to `facts` (CurrentHostFacts() calls it). No-op when no
// simulation is set or it is not compiled in.
void ApplyQnnDeviceSimulation(HostFacts* facts);

}  // namespace sherpa_onnx
