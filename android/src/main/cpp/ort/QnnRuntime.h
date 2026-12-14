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
// them by name (libQnnHtp.so, libQnnSystem.so) and keeps them loaded for the rest of the process:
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
// PrepareQnnRuntime changes the process environment: call it before any engine is created (the
// environment is read by FastRPC when the first device is created, and setenv is not thread safe
// against other code reading the environment).

#include <string>

namespace sherpa_onnx {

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
  // dlopen name or path of the HTP backend library.
  std::string backend_library = "libQnnHtp.so";
};

// getProviders -> backendCreate -> deviceCreate -> backendGetBuildId, then everything is freed
// again (the library stays loaded). Never throws, never exits. Serialized: one probe at a time.
QnnRuntimeProbe ProbeQnnRuntime(const QnnRuntimeOptions& options = {});

struct QnnPrepareOptions {
  // Directory with the Skel libraries (the app's own, e.g. extracted from its package); may be empty.
  std::string skel_dir;
  // The app's native library directory (ApplicationInfo.nativeLibraryDir); may be empty.
  std::string native_library_dir;
  std::string backend_library = "libQnnHtp.so";
  std::string system_library = "libQnnSystem.so";
};

struct QnnPrepareResult {
  // The backend library is loaded and ADSP_LIBRARY_PATH is set.
  bool ok = false;
  // ok | library_missing | system_library_missing | adsp_path_failed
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
// existing value is empty. ';' separated.
std::string ComposeAdspLibraryPath(const std::string& skel_dir, const std::string& native_library_dir,
                                   const char* existing);

// Sets ADSP_LIBRARY_PATH (idempotent: an entry already present is not added again) and loads the
// QNN libraries for the rest of the process. A missing library is a result, not an error
// (`library_missing`, or `system_library_missing` for libQnnSystem.so).
QnnPrepareResult PrepareQnnRuntime(const QnnPrepareOptions& options);

// Debug-only: `stage` is one of the probe reasons (ok, library_missing, ...); "" clears. Returns
// whether simulation is compiled into this build (false in release builds, where nothing is set).
bool SetQnnRuntimeSimulation(const std::string& stage);

}  // namespace sherpa_onnx
