#include "NativeDiagnostic.h"
#include "jni/jni_utf8.h"
#include "ort/OomInjection.h"

#include <jni.h>

#include <string>

extern "C" {

JNIEXPORT void JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeInitDiagnostics(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jboolean enabled,
    jboolean installSignalHandler) {
  sherpa::diag::SetEnabled(enabled == JNI_TRUE);
  sherpa::diag::SetInstallSignalHandler(installSignalHandler == JNI_TRUE);
  sherpa::diag::Init(installSignalHandler == JNI_TRUE);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeGetDiagnosticSnapshot(JNIEnv* env, jobject /*thiz*/) {
  const std::string json = sherpa::diag::GetSnapshotJson();
  return sherpaonnx::NewJStringUtf8(env, json);
}

// Debug-only OOM injection switch (ort/OomInjection.h). `spec == null` clears the
// override. Returns whether injection is compiled into this build (false in release).
JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeSetDebugOomInjection(JNIEnv* env, jobject /*thiz*/, jstring spec) {
  if (spec == nullptr) {
    sherpaonnx::SetOomInjectionOverride(nullptr);
  } else {
    const std::string chars = sherpaonnx::JStringToUtf8(env, spec);
    sherpaonnx::SetOomInjectionOverride(chars.c_str());
  }
  return sherpaonnx::IsOomInjectionAvailable() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeGetDebugOomInjection(JNIEnv* env, jobject /*thiz*/) {
  return sherpaonnx::NewJStringUtf8(env, sherpaonnx::CurrentOomInjectionSpec());
}

} // extern "C"
