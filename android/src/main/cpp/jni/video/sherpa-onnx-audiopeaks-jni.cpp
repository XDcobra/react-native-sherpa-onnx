// Audio peaks (E11): the Android bridge. Thin: the shared C++ side
// (video/peaks/PeaksBridge) answers every call with a JSON object.

#include "jni/jni_utf8.h"
#include "peaks/PeaksBridge.h"
#include "peaks/PeaksFile.h"

#include <jni.h>

#include <mutex>
#include <string>
#include <vector>

namespace bridge = sherpa_onnx::video::peaks::bridge;

namespace {

std::string ToStd(JNIEnv* env, jstring s) {
  if (s == nullptr) return {};
  const char* c = env->GetStringUTFChars(s, nullptr);
  if (c == nullptr) return {};
  std::string out(c);
  env->ReleaseStringUTFChars(s, c);
  return out;
}

jstring ToJ(JNIEnv* env, const std::string& s) { return sherpaonnx::NewJStringUtf8(env, s); }

void EnsureDecoder() {
  static std::once_flag once;
  std::call_once(once, [] { sherpa_onnx::video::peaks::InstallPeaksFileDecoder(); });
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiopeaks_AudioPeaksNative_nativeCompute(
    JNIEnv* env, jobject, jint kind, jstring ref, jdoubleArray numbers, jstring operationId) {
  EnsureDecoder();
  std::vector<double> n;
  if (numbers != nullptr) {
    n.resize(static_cast<size_t>(env->GetArrayLength(numbers)));
    env->GetDoubleArrayRegion(numbers, 0, static_cast<jsize>(n.size()), n.data());
  }
  return ToJ(env, bridge::Compute(kind, ToStd(env, ref), n, ToStd(env, operationId)));
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiopeaks_AudioPeaksNative_nativeRenderImage(
    JNIEnv* env, jobject, jstring peaksId, jdoubleArray numbers, jstring waveColor,
    jstring backgroundColor) {
  std::vector<double> n;
  if (numbers != nullptr) {
    n.resize(static_cast<size_t>(env->GetArrayLength(numbers)));
    env->GetDoubleArrayRegion(numbers, 0, static_cast<jsize>(n.size()), n.data());
  }
  return ToJ(env, bridge::RenderImage(ToStd(env, peaksId), n, ToStd(env, waveColor),
                                      ToStd(env, backgroundColor)));
}

JNIEXPORT void JNICALL Java_com_sherpaonnx_audiopeaks_AudioPeaksNative_nativeCancel(
    JNIEnv* env, jobject, jstring operationId) {
  bridge::Cancel(ToStd(env, operationId));
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiopeaks_AudioPeaksNative_nativeRelease(
    JNIEnv* env, jobject, jstring peaksId) {
  return ToJ(env, bridge::Release(ToStd(env, peaksId)));
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiopeaks_AudioPeaksNative_nativeStats(
    JNIEnv* env, jobject) {
  return ToJ(env, bridge::Stats());
}

}  // extern "C"
