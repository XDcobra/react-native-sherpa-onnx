#include "common/SoNativeEnvLock.h"
#include "ort/AcceleratorProbe.h"

#include <cstdint>

#if defined(__ANDROID__)
#include <android/log.h>
#include <dlfcn.h>
#endif

namespace sherpa_onnx {

#if !defined(__ANDROID__)

bool PinNnapiLibrary() { return false; }
bool HasNnapiAccelerator(int) { return false; }

#else

namespace {

constexpr const char* kLogTag = "SherpaOnnx";

constexpr int ANEURALNETWORKS_NO_ERROR = 0;
// Must match the enum values in the Android NDK NeuralNetworks.h:
// UNKNOWN = 0, OTHER = 1, CPU = 2, GPU = 3, ACCELERATOR = 4.
constexpr int32_t ANEURALNETWORKS_DEVICE_GPU = 3;
constexpr int32_t ANEURALNETWORKS_DEVICE_ACCELERATOR = 4;
struct ANeuralNetworksDeviceOpaque;
using ANeuralNetworksDevice = ANeuralNetworksDeviceOpaque*;

using GetDeviceCountFn = int (*)(uint32_t*);
using GetDeviceFn = int (*)(uint32_t, ANeuralNetworksDevice*);
using GetTypeFn = int (*)(ANeuralNetworksDevice, int32_t*);

struct NnapiLib {
  void* handle = nullptr;
  GetDeviceCountFn get_device_count = nullptr;
  GetDeviceFn get_device = nullptr;
  GetTypeFn get_type = nullptr;
};

// Loaded once per process, never dlclose()d (see the header).
const NnapiLib& Nnapi() {
  static const NnapiLib nnapi = [] {
    NnapiLib lib;
    // The symbols are in libneuralnetworks.so (runtime) or libandroid.so; try both.
    const char* libs[] = {"libneuralnetworks.so", "libandroid.so"};
    for (const char* name : libs) {
      lib.handle = dlopen(name, RTLD_NOW);
      if (lib.handle) break;
      __android_log_print(ANDROID_LOG_INFO, kLogTag, "NNAPI: dlopen(%s) failed: %s", name, dlerror());
    }
    if (!lib.handle) return lib;
    lib.get_device_count = reinterpret_cast<GetDeviceCountFn>(dlsym(lib.handle, "ANeuralNetworks_getDeviceCount"));
    lib.get_device = reinterpret_cast<GetDeviceFn>(dlsym(lib.handle, "ANeuralNetworks_getDevice"));
    lib.get_type = reinterpret_cast<GetTypeFn>(dlsym(lib.handle, "ANeuralNetworksDevice_getType"));
    if (!lib.get_device_count || !lib.get_device || !lib.get_type) {
      __android_log_print(ANDROID_LOG_INFO, kLogTag,
                          "NNAPI: dlsym failed (getCount=%p getDevice=%p getType=%p): %s",
                          reinterpret_cast<void*>(lib.get_device_count), reinterpret_cast<void*>(lib.get_device),
                          reinterpret_cast<void*>(lib.get_type), dlerror());
      lib.get_device_count = nullptr;
      lib.get_device = nullptr;
      lib.get_type = nullptr;
    }
    return lib;
  }();
  return nnapi;
}

}  // namespace

bool PinNnapiLibrary() {
  std::shared_lock environment(NativeEnvMutex());
  return Nnapi().handle != nullptr;
}

bool HasNnapiAccelerator(int sdk_int) {
  std::shared_lock environment(NativeEnvMutex());
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "NNAPI hasAccelerator: called (runtime SDK=%d)", sdk_int);
  if (sdk_int < 29) {
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "NNAPI: SDK %d < 29, returning false", sdk_int);
    return false;
  }
  const NnapiLib& nnapi = Nnapi();
  if (!nnapi.get_device_count || !nnapi.get_device || !nnapi.get_type) return false;
  uint32_t num_devices = 0;
  int err = nnapi.get_device_count(&num_devices);
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "NNAPI getDeviceCount: err=%d numDevices=%u", err, num_devices);
  if (err != ANEURALNETWORKS_NO_ERROR || num_devices == 0) return false;
  bool has_accelerator = false;
  for (uint32_t i = 0; i < num_devices; ++i) {
    ANeuralNetworksDevice device = nullptr;
    err = nnapi.get_device(i, &device);
    if (err != ANEURALNETWORKS_NO_ERROR || !device) {
      __android_log_print(ANDROID_LOG_INFO, kLogTag, "NNAPI device[%u] getDevice: err=%d device=%p", i, err,
                          reinterpret_cast<void*>(device));
      continue;
    }
    int32_t type = 0;
    const int type_err = nnapi.get_type(device, &type);
    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "NNAPI device[%u] getType: err=%d type=%d (1=OTHER 2=CPU 3=GPU 4=ACCELERATOR)", i,
                        type_err, type);
    if (type_err == ANEURALNETWORKS_NO_ERROR &&
        (type == ANEURALNETWORKS_DEVICE_ACCELERATOR || type == ANEURALNETWORKS_DEVICE_GPU)) {
      has_accelerator = true;
    }
  }
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "NNAPI hasAccelerator result=%s", has_accelerator ? "true" : "false");
  return has_accelerator;
}

#endif

}  // namespace sherpa_onnx
