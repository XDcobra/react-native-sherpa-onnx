// Native audio mixer (E21): the Android bridge. Thin: the shared C++ side
// (video/mix/MixBridge) answers every call with a JSON object.

#include "jni/jni_utf8.h"
#include "mix/MixBridge.h"
#include "mix/MixFileDecode.h"
#include "platform/android/JniAudioTrackRenderer.h"

#include <jni.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bridge = sherpa_onnx::video::mix::bridge;

namespace {

jstring ToJ(JNIEnv* env, const std::string& s) { return sherpaonnx::NewJStringUtf8(env, s); }

std::vector<double> Numbers(JNIEnv* env, jdoubleArray a) {
  std::vector<double> v;
  if (a == nullptr) return v;
  v.resize(static_cast<size_t>(env->GetArrayLength(a)));
  env->GetDoubleArrayRegion(a, 0, static_cast<jsize>(v.size()), v.data());
  return v;
}

std::vector<std::string> Strings(JNIEnv* env, jobjectArray a) {
  std::vector<std::string> v;
  if (a == nullptr) return v;
  const jsize n = env->GetArrayLength(a);
  for (jsize i = 0; i < n; ++i) {
    auto s = static_cast<jstring>(env->GetObjectArrayElement(a, i));
    v.push_back(sherpaonnx::JStringToUtf8(env, s));
    env->DeleteLocalRef(s);
  }
  return v;
}

void EnsureDecoder() {
  static std::once_flag once;
  std::call_once(once, [] { sherpa_onnx::video::mix::InstallMixFileDecoder(); });
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiomix_AudioMixNative_nativeCreate(
    JNIEnv* env, jobject, jdoubleArray numbers, jobjectArray strings, jstring spoolDir) {
  EnsureDecoder();
  return ToJ(env, bridge::Create(Numbers(env, numbers), Strings(env, strings),
                                 sherpaonnx::JStringToUtf8(env, spoolDir)));
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiomix_AudioMixNative_nativeUpdate(
    JNIEnv* env, jobject, jstring id, jdoubleArray numbers, jobjectArray strings) {
  EnsureDecoder();
  return ToJ(env, bridge::Update(sherpaonnx::JStringToUtf8(env, id), Numbers(env, numbers), Strings(env, strings)));
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiomix_AudioMixNative_nativeRenderToBuffer(
    JNIEnv* env, jobject, jstring id, jlong fromUs, jlong toUs, jstring spoolDir) {
  return ToJ(env, bridge::RenderToBuffer(sherpaonnx::JStringToUtf8(env, id), fromUs, toUs, sherpaonnx::JStringToUtf8(env, spoolDir)));
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiomix_AudioMixNative_nativeMeasure(
    JNIEnv* env, jobject, jstring id, jlongArray ranges) {
  std::vector<int64_t> r;
  if (ranges != nullptr) {
    const jsize n = env->GetArrayLength(ranges);
    std::vector<jlong> tmp(static_cast<size_t>(n));
    env->GetLongArrayRegion(ranges, 0, n, tmp.data());
    r.assign(tmp.begin(), tmp.end());
  }
  return ToJ(env, bridge::Measure(sherpaonnx::JStringToUtf8(env, id), r));
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiomix_AudioMixNative_nativeStatus(
    JNIEnv* env, jobject, jstring id) {
  return ToJ(env, bridge::StatusJson(sherpaonnx::JStringToUtf8(env, id)));
}

JNIEXPORT jboolean JNICALL Java_com_sherpaonnx_audiomix_AudioMixNative_nativeHasPlayer(
    JNIEnv* env, jobject, jstring id) {
  return bridge::HasPlayer(sherpaonnx::JStringToUtf8(env, id)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiomix_AudioMixNative_nativeOpenPlayer(
    JNIEnv* env, jobject, jstring id, jobject track) {
  auto out = std::make_unique<sherpa_onnx::video::preview::JniAudioTrackRenderer>();
  out->Bind(env, track);
  return ToJ(env, bridge::OpenPlayer(sherpaonnx::JStringToUtf8(env, id), std::move(out), nullptr));
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiomix_AudioMixNative_nativeCommand(
    JNIEnv* env, jobject, jstring id, jstring command, jdouble arg) {
  return ToJ(env, bridge::Command(sherpaonnx::JStringToUtf8(env, id), sherpaonnx::JStringToUtf8(env, command), arg));
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiomix_AudioMixNative_nativeAttachPreview(
    JNIEnv* env, jobject, jstring id, jstring playerId) {
  return ToJ(env, bridge::AttachPreview(sherpaonnx::JStringToUtf8(env, id), sherpaonnx::JStringToUtf8(env, playerId)));
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_audiomix_AudioMixNative_nativeRelease(
    JNIEnv* env, jobject, jstring id) {
  return ToJ(env, bridge::Release(sherpaonnx::JStringToUtf8(env, id)));
}

}  // extern "C"
