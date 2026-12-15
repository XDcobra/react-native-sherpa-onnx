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

/**
 * [JniAcquireOfflineInputOrThrow] for the range of a TypeScript call (`hasRange`, `startSample`,
 * `endSample` as sent): the range is clamped in C++ (so_clamp_sample_range), the bridge passes the
 * raw numbers. A range that clamps to no sample is not an error: `*rangeEmpty` is true and
 * `out->sampleRate` is set (see so_acquire_offline_input).
 */
inline bool JniAcquireOfflineInputRangeOrThrow(JNIEnv* env, const OfflineRunCodes& codes,
                                               jstring bufferId, jboolean hasRange,
                                               jdouble startSample, jdouble endSample,
                                               PaOfflineSampleView* out, bool* rangeEmpty) {
  SoSampleRange range;
  range.has = hasRange == JNI_TRUE;
  range.start = startSample;
  range.end = endSample;
  const SoError err = so_acquire_offline_input(codes, sherpaonnx::JStringToUtf8(env, bufferId),
                                               range, out, rangeEmpty);
  if (!err) return true;
  so_throw_coded(env, err);
  return false;
}
