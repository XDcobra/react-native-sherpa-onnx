/**
 * Device facts the shared provider probe (ort/ProviderProbe.h) reads, Android only:
 * the NNAPI device list (the Qualcomm QNN runtime is ort/QnnRuntime.h).
 *
 * It loads a system library once per process and never dlcloses it. The NNAPI
 * device query makes a HIDL call that registers a pthread key whose destructor lives inside
 * libneuralnetworks.so; unloading the library would make the thread's exit call unmapped
 * code (SIGSEGV). ONNX Runtime and TFLite keep it loaded for the same reason. PinNnapiLibrary
 * loads the library without calling into it; the probe pins before it builds a session.
 */
#pragma once

namespace sherpa_onnx {

/** Loads libneuralnetworks.so for the rest of the process. false when it is not there. Android only. */
bool PinNnapiLibrary();

/**
 * true when an NNAPI device of type GPU or ACCELERATOR exists (the device list needs
 * Android API 29; below it false). `sdk_int` is the device's API level. Android only.
 */
bool HasNnapiAccelerator(int sdk_int);

}  // namespace sherpa_onnx
