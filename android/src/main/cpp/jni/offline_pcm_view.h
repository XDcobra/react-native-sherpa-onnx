#pragma once

#include "AudioRegistry.h"
#include "../common/OfflineAudioViewError.h"
#include "../common/OfflineRunCodes.h"
#include "jni_coded.h"
#include "jni_utf8.h"

#include <jni.h>

#include <string>

/** startSample/endSampleExclusive: both < 0 means the full offline buffer. */
inline bool JniAcquireOfflinePcm(JNIEnv* env, jstring bufferId, jint startSample,
                                 jint endSampleExclusive, PaOfflineSampleView* out,
                                 std::string* errorCode, std::string* errorMessage) {
  const std::string id = sherpaonnx::JStringToUtf8(env, bufferId);
  if (id.empty()) {
    if (errorCode) *errorCode = "AUDIO_INVALID_ARGUMENT";
    if (errorMessage) *errorMessage = "bufferId is required";
    return false;
  }
  return pa_acquire_offline_sample_view(id, static_cast<int>(startSample),
                                        static_cast<int>(endSampleExclusive), out, errorCode,
                                        errorMessage);
}

/**
 * Same, for a feature run: a failure throws the feature's coded error
 * (`NativeCodedException`, see `so_offline_audio_view_error`: a missing or empty id is
 * `notFoundCode`) and returns false; return from the entry point at once then.
 */
inline bool JniAcquireOfflinePcmOrThrow(JNIEnv* env, jstring bufferId, jint startSample,
                                        jint endSampleExclusive, PaOfflineSampleView* out,
                                        const char* notFoundCode) {
  const std::string id = sherpaonnx::JStringToUtf8(env, bufferId);
  std::string code;
  std::string message;
  if (!id.empty() &&
      pa_acquire_offline_sample_view(id, static_cast<int>(startSample),
                                     static_cast<int>(endSampleExclusive), out, &code, &message)) {
    return true;
  }
  so_throw_coded(env, so_offline_audio_view_error(notFoundCode, id, code, message));
  return false;
}

/**
 * Same, for an offline feature run (common/OfflineRunCodes.h): the input is checked in the one
 * order of every module (kind, existence and range, not empty). A failure throws the module's
 * coded error (`NativeCodedException`) and returns false; return from the entry point at once then.
 */
inline bool JniAcquireOfflineInputOrThrow(JNIEnv* env, const OfflineRunCodes& codes,
                                          jstring bufferId, jint startSample,
                                          jint endSampleExclusive, PaOfflineSampleView* out) {
  const SoError err = so_acquire_offline_input(codes, sherpaonnx::JStringToUtf8(env, bufferId),
                                               static_cast<int>(startSample),
                                               static_cast<int>(endSampleExclusive), out);
  if (!err) return true;
  so_throw_coded(env, err);
  return false;
}
