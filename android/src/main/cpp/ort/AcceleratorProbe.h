/**
 * Device facts the shared provider probe (ort/ProviderProbe.h) reads, Android only:
 * the NNAPI device list and whether the Qualcomm HTP backend can be created.
 *
 * Both load a system or vendor library once per process and never dlclose it. The NNAPI
 * device query makes a HIDL call that registers a pthread key whose destructor lives inside
 * libneuralnetworks.so; unloading the library would make the thread's exit call unmapped
 * code (SIGSEGV). ONNX Runtime and TFLite keep it loaded for the same reason. libQnnHtp.so
 * may register thread-exit destructors the same way. PinNnapiLibrary / PinQnnHtpLibrary
 * load the library without calling into it; the probe pins before it builds a session, so
 * ONNX Runtime's own unload (QnnBackendManager) cannot unmap the image either.
 */
#pragma once

namespace sherpa_onnx {

/** Loads libneuralnetworks.so for the rest of the process. false when it is not there. Android only. */
bool PinNnapiLibrary();

/** Loads libQnnHtp.so for the rest of the process. false when it is not there. Android only. */
bool PinQnnHtpLibrary();

/**
 * true when an NNAPI device of type GPU or ACCELERATOR exists (the device list needs
 * Android API 29; below it false). `sdk_int` is the device's API level. Android only.
 */
bool HasNnapiAccelerator(int sdk_int);

/** true when QnnBackend_create("QnnHtp") succeeds (and is freed again). Android only. */
bool CanInitQnnHtp();

}  // namespace sherpa_onnx
