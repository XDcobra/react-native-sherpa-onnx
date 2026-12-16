#include <jni.h>
#include "jni/jni_coded.h"
#include "jni/jni_utf8.h"

#include "AudioRegistry.h"
#include "PaLiveRetention.h"
#include "PaResample.h"
#include "jni/audiobuffer/pinned_live.h"
#include "common/OfflineRunCodes.h"

#include <mutex>
#include <string>
#include <vector>

namespace {

std::mutex gAudioCallbackInitMutex;
JavaVM *gAudioVm = nullptr;
jclass gAudioNativeClass = nullptr;
jmethodID gFramesAppendedMid = nullptr;

constexpr const char *kSourceModifiedCode = "AUDIO_BUFFER_SOURCE_MODIFIED";
constexpr const char *kNotRecordingCode = "AUDIO_BUFFER_NOT_RECORDING";

/** Throws `PipelineAudioException(code, message)`: the callers map it like any pipeline failure. */
void ThrowPipelineAudioException(JNIEnv *env, const std::string &code, const std::string &message) {
  sherpaonnx::JniThrowCodedAs(env, "com/sherpaonnx/audio/pipeline/PipelineAudioException",
                              code.c_str(), message);
}

void ForwardFramesAppended(const std::string &bufferId, int sampleRate,
                           const PaLiveFramesAppendedPayload &p) {
  if (gAudioVm == nullptr || gAudioNativeClass == nullptr || gFramesAppendedMid == nullptr) return;
  JNIEnv *env = nullptr;
  bool attached = false;
  const jint got = gAudioVm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
  if (got == JNI_EDETACHED) {
    if (gAudioVm->AttachCurrentThread(&env, nullptr) != 0) return;
    attached = true;
  } else if (got != JNI_OK) {
    return;
  }
  jstring jid = sherpaonnx::NewJStringUtf8(env, bufferId);
  env->CallStaticVoidMethod(gAudioNativeClass, gFramesAppendedMid, jid, (jint)sampleRate,
                            (jint)p.appendKind, (jint)p.ingressSource, (jint)p.pipelineWriter,
                            (jint)p.frameCount, (jlong)p.totalSamplesWritten);
  if (env->ExceptionCheck()) env->ExceptionClear();
  env->DeleteLocalRef(jid);
  if (attached) gAudioVm->DetachCurrentThread();
}

// The Kotlin LiveEntry sends the event of its own appends (with the mic / pipeline origin).
struct CallerSendsAppendEvent {
  CallerSendsAppendEvent() { pa_live_append_event_from_caller = true; }
  ~CallerSendsAppendEvent() { pa_live_append_event_from_caller = false; }
};

jstring utf8ToJstring(JNIEnv *env, const std::string &s) {
  return sherpaonnx::NewJStringUtf8(env, s);
}

jfloatArray vectorToJfloatArray(JNIEnv *env, const std::vector<float> &v) {
  jfloatArray arr = env->NewFloatArray((jsize)v.size());
  if (!arr) return nullptr;
  if (!v.empty()) {
    env->SetFloatArrayRegion(arr, 0, (jsize)v.size(), v.data());
  }
  return arr;
}

}  // namespace

namespace {

constexpr const char *kCursorLagCode = "AUDIO_CURSOR_LAG_EXCEEDED";

/**
 * Copies a drain into [out]: the array is pinned for the copy only. A cursor that fell behind the
 * retained data throws `PipelineAudioException(AUDIO_CURSOR_LAG_EXCEEDED)` (the workers and the
 * PCM player end their pipeline with that code instead of polling an empty cursor forever); any
 * other failure (buffer gone, bad arguments) still reads as 0 samples.
 */
template <typename Drain>
jint DrainInto(JNIEnv *env, jfloatArray out, jint outOffset, jint maxSamples, Drain drain) {
  if (!out || maxSamples <= 0 || outOffset < 0) return 0;
  const jsize len = env->GetArrayLength(out);
  if (outOffset >= len) return 0;
  const int capacity = static_cast<int>(len - outOffset);
  const int toCopy = maxSamples < capacity ? maxSamples : capacity;
  if (toCopy <= 0) return 0;

  jfloat *elems = static_cast<jfloat *>(env->GetPrimitiveArrayCritical(out, nullptr));
  if (!elems) return 0;
  int copied = 0;
  std::string errCode, errMsg;
  const bool ok = drain(elems + outOffset, toCopy, &copied, &errCode, &errMsg);
  env->ReleasePrimitiveArrayCritical(out, elems, ok ? 0 : JNI_ABORT);
  if (!ok && errCode == kCursorLagCode) {
    ThrowPipelineAudioException(env, errCode, errMsg);
    return 0;
  }
  return ok ? copied : 0;
}

}  // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeInit(JNIEnv *env, jclass,
                                                                jstring cacheDir,
                                                                jlong totalRamBytes) {
  pa_configure_cache_dir(sherpaonnx::JStringToUtf8(env, cacheDir));
  pa_configure_threshold((uint64_t)totalRamBytes);
  pa_sweepOrphanedTempFiles();
  pa_cleanupOrphanedOrchestrationFiles();
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeInstallFramesAppendedSink(JNIEnv *env,
                                                                                    jclass cls) {
  std::lock_guard<std::mutex> lock(gAudioCallbackInitMutex);
  if (gAudioNativeClass != nullptr) return;
  JavaVM *vm = nullptr;
  if (env->GetJavaVM(&vm) != JNI_OK || vm == nullptr) return;
  const jmethodID method = env->GetStaticMethodID(cls, "onNativeFramesAppended",
                                                 "(Ljava/lang/String;IIIIIJ)V");
  if (method == nullptr) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    return;
  }
  const auto globalClass = static_cast<jclass>(env->NewGlobalRef(cls));
  if (globalClass == nullptr) return;
  // The sink mutex publishes these values to event producers. They stay fixed after registration.
  gAudioVm = vm;
  gFramesAppendedMid = method;
  gAudioNativeClass = globalClass;
  pa_set_live_frames_appended_sink(ForwardFramesAppended);
}

JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeThresholdBytes(JNIEnv *, jclass,
                                                                         jboolean fileOrigin) {
  return (jlong)(fileOrigin ? pa_file_origin_threshold_bytes() : pa_heap_origin_threshold_bytes());
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeCreateOfflineFromSamples(
    JNIEnv *env, jclass, jfloatArray samples, jint sampleRate, jint channelCount) {
  if (!samples) return nullptr;
  jsize n = env->GetArrayLength(samples);
  std::vector<float> buf((size_t)n);
  if (n > 0) env->GetFloatArrayRegion(samples, 0, n, buf.data());
  std::string json, errCode, errMsg;
  if (!pa_create_offline_from_samples(buf.data(), buf.size(), sampleRate, channelCount, &json,
                                      &errCode, &errMsg)) {
    return nullptr;
  }
  // Return bufferId only — parse from json roughly
  auto pos = json.find("\"bufferId\":\"");
  if (pos == std::string::npos) return nullptr;
  pos += 12;
  auto end = json.find('"', pos);
  return utf8ToJstring(env, json.substr(pos, end - pos));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeCreateEmptyOffline(
    JNIEnv *env, jclass, jint sampleRate, jint channelCount) {
  std::string id, errCode, errMsg;
  if (!pa_create_empty_offline(sampleRate, channelCount, &id, &errCode, &errMsg)) return nullptr;
  return utf8ToJstring(env, id);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeCreateLive(
    JNIEnv *env, jclass, jint sampleRate, jint channelCount, jdouble windowSec, jstring mode,
    jstring path, jdouble maxMs, jstring trim, jdouble trimMaxMs, jboolean sdkOwnedPath,
    jstring tempDir, jboolean emitEvents, jint minIntervalMs) {
  std::string id, errCode, errMsg;
  PaLiveSpoolOptions spool;
  const auto retentionMode = sherpaonnx::JStringToUtf8(env, mode);
  if (const char *error = ResolveLiveRetention(
          retentionMode, sherpaonnx::JStringToUtf8(env, path), maxMs,
          sherpaonnx::JStringToUtf8(env, trim), trimMaxMs, sdkOwnedPath == JNI_TRUE,
          sherpaonnx::JStringToUtf8(env, tempDir), &spool)) {
    ThrowPipelineAudioException(env, "AUDIO_INVALID_ARGUMENT", error);
    return nullptr;
  }
  if (!pa_create_live(sampleRate, channelCount, windowSec, spool, emitEvents == JNI_TRUE,
                      minIntervalMs, &id, &errCode, &errMsg)) {
    ThrowPipelineAudioException(env, errCode, errMsg);
    return nullptr;
  }
  return utf8ToJstring(env, id);
}

// The Kotlin appends answer a jlong: (samples put into the buffer << 1) | (1 when the append
// went through completely). The count is the exact one of this call, also for an append that
// ended early (a cancel, a finalize or a release between two ring-sized parts), so concurrent
// producers never see each other's samples in it.
static inline jlong packAppendResult(bool ok, size_t written) {
  return (static_cast<jlong>(written) << 1) | (ok ? 1 : 0);
}

JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeAppendSamplesToLive(
    JNIEnv *env, jclass, jstring bufferId, jfloatArray samples, jint sampleRate) {
  // Pin float[] like Int16 — no GetFloatArrayRegion + heap vector.
  // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #3 / D-A1).
  if (!samples) return packAppendResult(false, 0);
  const jsize n = env->GetArrayLength(samples);
  if (n <= 0) return packAppendResult(false, 0);

  // Resolve id before critical — no other JNI calls while array is pinned.
  const std::string id = sherpaonnx::JStringToUtf8(env, bufferId);
  jfloat *elems = static_cast<jfloat *>(env->GetPrimitiveArrayCritical(samples, nullptr));
  if (!elems) return packAppendResult(false, 0);
  std::string errCode, errMsg;
  bool ok = false;
  size_t written = 0;
  {
    CallerSendsAppendEvent callerSends;
    ok = pa_append_samples_to_live(id, elems, (size_t)n, sampleRate, &errCode, &errMsg, &written);
  }
  env->ReleasePrimitiveArrayCritical(samples, elems, JNI_ABORT);
  return packAppendResult(ok, written);
}

/**
 * The preflight of an offline feature run (common/OfflineRunCodes.h), one call before the helper
 * starts: input kind / existence / range / empty, then an audio output, then a segment output. Throws the module's
 * coded error; an empty id skips that buffer.
 */
JNIEXPORT void JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativePreflightOfflineRun(
    JNIEnv *env, jclass, jint runId, jstring audioInBufferId, jint startSample,
    jint endSampleExclusive, jstring audioOutBufferId, jboolean outRequireInMemory,
    jstring segmentOutBufferId) {
  const OfflineRunCodes *codes = so_offline_run_codes_for(static_cast<int>(runId));
  if (codes == nullptr) {
    sherpaonnx::JniThrowCoded(env, "AUDIO_INVALID_ARGUMENT", "Unknown offline run id");
    return;
  }
  so_throw_coded(env, so_preflight_offline_audio(
                          *codes, sherpaonnx::JStringToUtf8(env, audioInBufferId),
                          static_cast<int>(startSample), static_cast<int>(endSampleExclusive),
                          sherpaonnx::JStringToUtf8(env, audioOutBufferId),
                          outRequireInMemory == JNI_TRUE,
                          sherpaonnx::JStringToUtf8(env, segmentOutBufferId)));
}

JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeAppendSamplesToLiveWaiting(
    JNIEnv *env, jclass, jstring bufferId, jfloatArray samples, jint sampleRate,
    jlong abortFlagAddr) {
  // A copy, not a Critical pin: the append can wait for a reader, and a pinned array must not
  // be held across a blocking call.
  if (!samples) return packAppendResult(false, 0);
  const jsize n = env->GetArrayLength(samples);
  if (n <= 0) return packAppendResult(false, 0);
  const std::string id = sherpaonnx::JStringToUtf8(env, bufferId);
  // One buffer per decode thread, reused chunk after chunk (an ingest appends thousands of
  // equal-sized chunks): no allocation per call. Its capacity stays at the largest chunk this
  // thread appended (a few dozen KB for the ingest's 8192-sample chunks) until the thread ends;
  // resize() never shrinks it.
  thread_local std::vector<float> copy;
  copy.resize(static_cast<size_t>(n));
  env->GetFloatArrayRegion(samples, 0, n, copy.data());
  const auto *abort = reinterpret_cast<const std::atomic<bool> *>(abortFlagAddr);
  std::string errCode, errMsg;
  bool cancelled = false;
  bool ok = false;
  size_t written = 0;
  {
    // The Kotlin caller sends the frames-appended event with its own origin.
    CallerSendsAppendEvent callerSends;
    ok = pa_append_samples_to_live_waiting(
        id, copy.data(), copy.size(), sampleRate,
        PaLiveAppendOrigin::ingress(PaLiveIngressSource::Append), abort, &cancelled, &errCode,
        &errMsg, &written);
  }
  return packAppendResult(ok, written);
}

JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeAppendInt16SamplesToLive(
    JNIEnv *env, jclass, jstring bufferId, jshortArray samples, jint sampleCount,
    jint sampleRate, jboolean fromMic) {
  // Pin short[] via Critical (no GetShortArrayRegion + heap vector).
  // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — Int16 Critical JNI).
  if (!samples) return packAppendResult(false, 0);
  if (sampleCount <= 0 || sampleCount > env->GetArrayLength(samples)) return packAppendResult(false, 0);

  // Resolve id before critical — no other JNI calls while array is pinned.
  const std::string id = sherpaonnx::JStringToUtf8(env, bufferId);
  jshort *elems = static_cast<jshort *>(env->GetPrimitiveArrayCritical(samples, nullptr));
  if (!elems) return packAppendResult(false, 0);
  std::string errCode, errMsg;
  bool ok = false;
  size_t written = 0;
  {
    CallerSendsAppendEvent callerSends;
    const auto source = fromMic == JNI_TRUE ? PaLiveIngressSource::Mic : PaLiveIngressSource::Append;
    ok = pa_append_int16_samples_to_live(id, reinterpret_cast<const int16_t *>(elems),
                                         (size_t)sampleCount, sampleRate, &errCode, &errMsg,
                                         &written, source);
  }
  env->ReleasePrimitiveArrayCritical(samples, elems, JNI_ABORT);
  return packAppendResult(ok, written);
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeFinalizeLive(JNIEnv *env, jclass,
                                                                        jstring bufferId) {
  std::string errCode, errMsg;
  return pa_finalize_live(sherpaonnx::JStringToUtf8(env, bufferId), &errCode, &errMsg) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeRelease(JNIEnv *env, jclass,
                                                                   jstring bufferId) {
  return pa_release_buffer(sherpaonnx::JStringToUtf8(env, bufferId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jfloatArray JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeReadAllOfflineSamples(JNIEnv *env,
                                                                                 jclass,
                                                                                 jstring bufferId) {
  std::vector<float> samples;
  int sr = 0;
  const std::string id = sherpaonnx::JStringToUtf8(env, bufferId);
  if (!pa_read_offline_samples(id, &samples, &sr)) {
    auto entry = pa_get_offline_entry(id);
    if (entry && entry->sourceModified()) {
      ThrowPipelineAudioException(env, kSourceModifiedCode,
                                  "The file this audio buffer maps was changed after the buffer was created");
    }
    return nullptr;
  }
  return vectorToJfloatArray(env, samples);
}

JNIEXPORT jfloatArray JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeReadOfflineSlice(
    JNIEnv *env, jclass, jstring bufferId, jint start, jint count) {
  std::vector<float> out;
  std::string errCode, errMsg;
  if (!pa_get_offline_samples_slice(sherpaonnx::JStringToUtf8(env, bufferId), start, count, &out, &errCode,
                                    &errMsg)) {
    if (errCode == kSourceModifiedCode) ThrowPipelineAudioException(env, errCode, errMsg);
    return nullptr;
  }
  return vectorToJfloatArray(env, out);
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeReadOfflineInto(
    JNIEnv *env, jclass, jstring bufferId, jint start, jfloatArray out, jint outOffset,
    jint maxSamples) {
  if (!out || maxSamples <= 0 || outOffset < 0 || start < 0) return 0;
  const jsize len = env->GetArrayLength(out);
  if (outOffset >= len) return 0;
  const int capacity = static_cast<int>(len - outOffset);
  const int toCopy = maxSamples < capacity ? maxSamples : capacity;
  if (toCopy <= 0) return 0;

  // Resolve id before critical — no other JNI calls while array is pinned.
  const std::string id = sherpaonnx::JStringToUtf8(env, bufferId);
  jfloat *elems = static_cast<jfloat *>(env->GetPrimitiveArrayCritical(out, nullptr));
  if (!elems) return 0;
  int copied = 0;
  std::string errCode, errMsg;
  const bool ok =
      pa_copy_offline_samples(id, start, elems + outOffset, toCopy, &copied, &errCode, &errMsg);
  env->ReleasePrimitiveArrayCritical(out, elems, ok ? 0 : JNI_ABORT);
  if (!ok && (errCode == kSourceModifiedCode || errCode == "AUDIO_BUFFER_NOT_FOUND")) {
    ThrowPipelineAudioException(env, errCode, errMsg);
    return 0;
  }
  return ok ? copied : 0;
}

/** True when the caller's file this offline buffer maps was changed in place. */
JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeOfflineSourceModified(
    JNIEnv *env, jclass, jstring bufferId) {
  auto entry = pa_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  return entry && entry->sourceModified() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jfloatArray JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeReadLiveSlice(JNIEnv *env, jclass,
                                                                         jstring bufferId,
                                                                         jint start, jint count) {
  std::vector<float> out;
  std::string errCode, errMsg;
  if (!pa_get_live_samples_slice(sherpaonnx::JStringToUtf8(env, bufferId), start, count, &out, &errCode,
                                 &errMsg)) {
    return nullptr;
  }
  return vectorToJfloatArray(env, out);
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeOfflineNumSamples(JNIEnv *env, jclass,
                                                                             jstring bufferId) {
  int sr = 0, n = 0;
  std::string errCode, errMsg;
  if (!pa_get_offline_metadata(sherpaonnx::JStringToUtf8(env, bufferId), &sr, &n, &errCode, &errMsg)) return -1;
  return n;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeOfflineSampleRate(JNIEnv *env, jclass,
                                                                             jstring bufferId) {
  int sr = 0, n = 0;
  std::string errCode, errMsg;
  if (!pa_get_offline_metadata(sherpaonnx::JStringToUtf8(env, bufferId), &sr, &n, &errCode, &errMsg)) return -1;
  return sr;
}

// Channels of an offline buffer (interleaved samples); -1 when it is unknown.
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeOfflineChannelCount(JNIEnv *env, jclass,
                                                                               jstring bufferId) {
  std::lock_guard<std::mutex> lock(g_pa_mutex);
  auto it = g_pa_offline.find(sherpaonnx::JStringToUtf8(env, bufferId));
  if (it == g_pa_offline.end() || !it->second) return -1;
  return it->second->channelCount;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeIsOffline(JNIEnv *env, jclass,
                                                                     jstring bufferId) {
  std::lock_guard<std::mutex> lock(g_pa_mutex);
  return g_pa_offline.count(sherpaonnx::JStringToUtf8(env, bufferId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeIsLive(JNIEnv *env, jclass,
                                                                  jstring bufferId) {
  std::lock_guard<std::mutex> lock(g_pa_mutex);
  return g_pa_live.count(sherpaonnx::JStringToUtf8(env, bufferId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeIsInvalidatedLive(JNIEnv *env, jclass,
                                                                             jstring bufferId) {
  return pa_is_live_invalidated(sherpaonnx::JStringToUtf8(env, bufferId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeCreateOfflineFromF32File(
    JNIEnv *env, jclass, jstring path, jint sampleRate, jint channelCount) {
  std::string id, errCode, errMsg;
  if (!pa_create_offline_from_f32_file(sherpaonnx::JStringToUtf8(env, path), sampleRate, channelCount, &id,
                                       &errCode, &errMsg)) {
    return nullptr;
  }
  return utf8ToJstring(env, id);
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeAdoptIfEmpty(JNIEnv *env, jclass,
                                                                        jstring bufferId,
                                                                        jfloatArray samples,
                                                                        jint producerSampleRate) {
  if (!samples) return JNI_FALSE;
  jsize n = env->GetArrayLength(samples);
  std::vector<float> buf((size_t)n);
  if (n > 0) env->GetFloatArrayRegion(samples, 0, n, buf.data());
  std::string errCode, errMsg;
  return pa_adopt_offline_samples_if_empty(sherpaonnx::JStringToUtf8(env, bufferId), std::move(buf), &errCode,
                                           &errMsg, static_cast<int>(producerSampleRate))
             ? JNI_TRUE
             : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativePopulateOfflineIfEmpty(
    JNIEnv *env, jclass, jstring targetBufferId, jstring sourceBufferId) {
  std::string errCode, errMsg;
  return pa_populate_offline_from_source_if_empty(sherpaonnx::JStringToUtf8(env, targetBufferId),
                                                  sherpaonnx::JStringToUtf8(env, sourceBufferId), &errCode,
                                                  &errMsg)
             ? JNI_TRUE
             : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeUpgradeToMmap(JNIEnv *env, jclass,
                                                                         jstring bufferId) {
  pa_upgradeToMmapIfNeeded(sherpaonnx::JStringToUtf8(env, bufferId));
}

/**
 * Moves a finalized live buffer into a new offline buffer at targetRate (<= 0 keeps the rate):
 * the shared pa_move_live_to_offline_resampled. Returns {bufferId, "", ""} on success and
 * {"", errorCode, errorMessage} on failure; a failed move leaves the live buffer untouched.
 */
JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeMoveLiveToOffline(
    JNIEnv *env, jclass, jstring liveBufferId, jint targetRate) {
  // The result array comes first: once the move commits there is no way back, so nothing
  // after it may fail for want of the array.
  jclass stringClass = env->FindClass("java/lang/String");
  if (!stringClass) return nullptr;
  jobjectArray out = env->NewObjectArray(3, stringClass, nullptr);
  env->DeleteLocalRef(stringClass);
  if (!out) return nullptr;

  const std::string liveId = sherpaonnx::JStringToUtf8(env, liveBufferId);
  std::string offlineId, errCode, errMsg;
  bool moved = false;
  try {
    moved = pa_move_live_to_offline_resampled(liveId, targetRate, &offlineId, &errCode, &errMsg);
  } catch (...) {
    // The id is assigned before the move commits: a live buffer that is gone with an id
    // in hand was moved and is reported as such, else the move did not happen.
    moved = !offlineId.empty() && pa_get_offline_entry(offlineId) != nullptr;
    if (!moved) {
      errCode = "AUDIO_INTERNAL_ERROR";
      errMsg = "Moving the live buffer failed";
    }
  }
  if (!moved) {
    offlineId.clear();
    if (errCode.empty()) errCode = "AUDIO_INTERNAL_ERROR";
  } else {
    errCode.clear();
    errMsg.clear();
  }
  const std::string values[3] = {offlineId, errCode, errMsg};
  for (jsize i = 0; i < 3; ++i) {
    jstring value = utf8ToJstring(env, values[i]);
    if (!value && !values[i].empty()) {
      // Cannot report a committed move: free the new buffer instead of leaking its id.
      if (moved) pa_release_buffer(offlineId);
      return nullptr;
    }
    env->SetObjectArrayElement(out, i, value);
    if (value) env->DeleteLocalRef(value);
  }
  return out;
}

/** Returns {bufferId, "", ""} on success and {"", errorCode, errorMessage} on failure. */
JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeCloneOffline(JNIEnv *env, jclass,
                                                                        jstring sourceBufferId) {
  std::string offlineId, errCode, errMsg;
  if (!pa_clone_offline(sherpaonnx::JStringToUtf8(env, sourceBufferId), &offlineId, &errCode, &errMsg)) {
    offlineId.clear();
    if (errCode.empty()) errCode = "AUDIO_INTERNAL_ERROR";
  }
  jclass stringClass = env->FindClass("java/lang/String");
  if (!stringClass) return nullptr;
  jobjectArray out = env->NewObjectArray(3, stringClass, nullptr);
  env->DeleteLocalRef(stringClass);
  if (!out) return nullptr;
  const std::string values[3] = {offlineId, errCode, errMsg};
  for (jsize i = 0; i < 3; ++i) {
    jstring value = utf8ToJstring(env, values[i]);
    env->SetObjectArrayElement(out, i, value);
    if (value) env->DeleteLocalRef(value);
  }
  return out;
}

/**
 * New offline buffer from frames [startFrame, endFrame) of an offline buffer at
 * targetRate (<= 0 keeps the rate). Returns {bufferId, errorCode, errorMessage}.
 */
JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeCreateOfflineFromOfflineRange(
    JNIEnv *env, jclass, jstring sourceBufferId, jlong startFrame, jlong endFrame,
    jint targetRate) {
  std::string offlineId, errCode, errMsg;
  pa_create_offline_from_offline_range(sherpaonnx::JStringToUtf8(env, sourceBufferId), startFrame,
                                       endFrame, targetRate, &offlineId, &errCode, &errMsg);
  jclass stringClass = env->FindClass("java/lang/String");
  jobjectArray out = env->NewObjectArray(3, stringClass, nullptr);
  env->DeleteLocalRef(stringClass);
  const std::string parts[3] = {offlineId, errCode, errMsg};
  for (int i = 0; i < 3; ++i) {
    jstring v = utf8ToJstring(env, parts[i]);
    env->SetObjectArrayElement(out, i, v);
    env->DeleteLocalRef(v);
  }
  return out;
}

/** Returns {bufferId, "", ""} on success and {"", errorCode, errorMessage} on failure. */
JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeCreateOfflineFromDifference(
    JNIEnv *env, jclass, jstring mixBufferId, jstring partBufferId, jfloat gain) {
  std::string offlineId, errCode, errMsg;
  if (!pa_create_offline_from_difference(sherpaonnx::JStringToUtf8(env, mixBufferId),
                                         sherpaonnx::JStringToUtf8(env, partBufferId), gain, &offlineId,
                                         &errCode, &errMsg)) {
    offlineId.clear();
    if (errCode.empty()) errCode = "AUDIO_INTERNAL_ERROR";
  }
  jclass stringClass = env->FindClass("java/lang/String");
  if (!stringClass) return nullptr;
  jobjectArray out = env->NewObjectArray(3, stringClass, nullptr);
  env->DeleteLocalRef(stringClass);
  if (!out) return nullptr;
  const std::string values[3] = {offlineId, errCode, errMsg};
  for (jsize i = 0; i < 3; ++i) {
    jstring value = utf8ToJstring(env, values[i]);
    env->SetObjectArrayElement(out, i, value);
    if (value) env->DeleteLocalRef(value);
  }
  return out;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeAppendOfflineToLive(
    JNIEnv *env, jclass, jstring liveBufferId, jstring offlineBufferId) {
  std::string errCode, errMsg;
  if (pa_append_offline_to_live(sherpaonnx::JStringToUtf8(env, liveBufferId),
                                sherpaonnx::JStringToUtf8(env, offlineBufferId), &errCode, &errMsg)) {
    return JNI_TRUE;
  }
  // A finalize that came after the Kotlin state check: the same code as the check.
  if (errCode == kNotRecordingCode) ThrowPipelineAudioException(env, errCode, errMsg);
  return JNI_FALSE;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeCreateCursor(JNIEnv *env, jclass,
                                                                        jstring liveBufferId) {
  // -1: no such live buffer, or it was moved or released (the caller reports it invalidated).
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  if (!live) return -1;
  return live->createCursorHandle();
}

JNIEXPORT jfloatArray JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeDrainCursor(JNIEnv *env, jclass,
                                                                       jstring liveBufferId,
                                                                       jint cursorId,
                                                                       jint maxSamples) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  if (!live) return nullptr;
  try {
    auto v = live->drainCursor(cursorId, maxSamples);
    return vectorToJfloatArray(env, v);
  } catch (...) {
    return nullptr;
  }
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeDrainCursorInto(
    JNIEnv *env, jclass, jstring liveBufferId, jint cursorId, jfloatArray out, jint outOffset,
    jint maxSamples) {
  if (cursorId < 0) return 0;
  // Resolve id before critical — no other JNI calls while array is pinned.
  const std::string id = sherpaonnx::JStringToUtf8(env, liveBufferId);
  return DrainInto(env, out, outOffset, maxSamples,
                   [&](float *dest, int n, int *copied, std::string *code, std::string *msg) {
                     return pa_drain_cursor_into(id, cursorId, dest, n, copied, code, msg);
                   });
}

JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativePinLive(JNIEnv *env, jclass,
                                                                   jstring liveBufferId) {
  // 0: no such live buffer (released or moved). Every non-zero handle needs one nativeUnpinLive.
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  if (!live) return 0;
  return static_cast<jlong>(so_pin_live(live));
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeUnpinLive(JNIEnv *, jclass,
                                                                     jlong handle) {
  so_unpin_live(static_cast<int64_t>(handle));
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativePinnedDrainCursorInto(
    JNIEnv *env, jclass, jlong handle, jint cursorId, jfloatArray out, jint outOffset,
    jint maxSamples) {
  if (handle == 0 || cursorId < 0) return 0;
  const PinnedLive &live = *reinterpret_cast<PinnedLive *>(handle);
  return DrainInto(env, out, outOffset, maxSamples,
                   [&](float *dest, int n, int *copied, std::string *code, std::string *msg) {
                     return pa_drain_entry_cursor_into(live, cursorId, dest, n, copied, code,
                                                       msg);
                   });
}

// The looks read the pinned entry's own flags (its id never changes): no id string per idle round.
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativePinnedInputAtEnd(JNIEnv *, jclass,
                                                                           jlong handle,
                                                                           jint cursorId) {
  if (handle == 0) return -1;
  const PinnedLive &live = *reinterpret_cast<PinnedLive *>(handle);
  if (!live) return -1;
  return pa_live_entry_input_at_end(live, live->bufferId, cursorId);
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativePinnedLiveInputState(JNIEnv *, jclass,
                                                                               jlong handle) {
  if (handle == 0) return -1;
  const PinnedLive &live = *reinterpret_cast<PinnedLive *>(handle);
  if (!live) return -1;
  return pa_live_entry_input_state(live, live->bufferId);
}

JNIEXPORT jfloatArray JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativePinnedReadLiveSlice(
    JNIEnv *env, jclass, jlong handle, jint startFrame, jint frameCount) {
  if (handle == 0 || startFrame < 0 || frameCount < 0) return nullptr;
  const PinnedLive &live = *reinterpret_cast<PinnedLive *>(handle);
  if (!live) return nullptr;
  return vectorToJfloatArray(env, live->getSamplesSlice(startFrame, frameCount));
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativePinnedReleaseCursor(JNIEnv *, jclass,
                                                                               jlong handle,
                                                                               jint cursorId) {
  if (handle == 0 || cursorId < 0) return;
  const PinnedLive &live = *reinterpret_cast<PinnedLive *>(handle);
  if (live) live->releaseCursor(cursorId);
}

JNIEXPORT jfloatArray JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativePeekCursor(JNIEnv *env, jclass,
                                                                      jstring liveBufferId,
                                                                      jint cursorId,
                                                                      jint maxSamples) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  if (!live) return nullptr;
  try {
    auto v = live->peekCursor(cursorId, maxSamples);
    return vectorToJfloatArray(env, v);
  } catch (...) {
    return nullptr;
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeReleaseCursor(JNIEnv *env, jclass,
                                                                         jstring liveBufferId,
                                                                         jint cursorId) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  if (live) live->releaseCursor(cursorId);
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeLiveSampleRate(JNIEnv *env, jclass,
                                                                          jstring liveBufferId) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  return live ? live->sampleRate : -1;
}

JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeLiveTotalSamples(JNIEnv *env, jclass,
                                                                            jstring liveBufferId) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  return live ? (jlong)live->totalSamplesWritten : -1;
}

JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeLiveNumSamples(JNIEnv *env, jclass,
                                                                          jstring liveBufferId) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  return live ? (jlong)live->numSamples() : -1;
}

JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeLiveRingEvictedSamples(
    JNIEnv *env, jclass, jstring liveBufferId) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  return live ? (jlong)live->totalSamplesDropped : -1;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeLiveState(JNIEnv *env, jclass,
                                                                     jstring liveBufferId) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  if (!live) return -1;
  return live->state == PaLiveEntry::FINISHED ? 1 : 0;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeLiveHasActiveSpool(JNIEnv *env, jclass,
                                                                             jstring liveBufferId) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  return live && live->hasActiveSpool ? JNI_TRUE : JNI_FALSE;
}

/**
 * Before a caller's file is opened for a truncating write: unlinks it when an offline buffer
 * maps it (see PaFileIdentity.h). 0: nothing to do, 1: the file was unlinked, 2: it is mapped
 * and could not be unlinked (the write must not go on).
 */
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativePrepareForOverwrite(JNIEnv *env,
                                                                             jclass,
                                                                             jstring path) {
  return static_cast<jint>(pa_prepare_path_for_overwrite(sherpaonnx::JStringToUtf8(env, path)));
}

/** A write to the spool failed (see PaLiveEntry::spoolFailed). */
JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeLiveSpoolFailed(JNIEnv *env, jclass,
                                                                         jstring liveBufferId) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  return live && live->spoolFailed ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeLiveSpoolPath(JNIEnv *env, jclass,
                                                                        jstring liveBufferId) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  if (!live || live->spoolPath.empty()) return nullptr;
  return utf8ToJstring(env, live->spoolPath);
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeLiveActiveCursorCount(
    JNIEnv *env, jclass, jstring liveBufferId) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  if (!live) return 0;
  return live->activeCursorCount();
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeSeekCursor(JNIEnv *env, jclass,
                                                                     jstring liveBufferId,
                                                                     jint cursorId,
                                                                     jlong absolutePos) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  if (live) live->seekCursor(cursorId, (int64_t)absolutePos);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeEnableSpool(JNIEnv *env, jclass,
                                                                      jstring liveBufferId,
                                                                      jstring path,
                                                                      jboolean temporary) {
  auto live = pa_get_live_entry(sherpaonnx::JStringToUtf8(env, liveBufferId));
  if (live) live->enableSpool(sherpaonnx::JStringToUtf8(env, path), temporary == JNI_TRUE);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeOfflineStorageKind(JNIEnv *env, jclass,
                                                                              jstring bufferId) {
  std::shared_ptr<PaOfflineEntry> off;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto it = g_pa_offline.find(sherpaonnx::JStringToUtf8(env, bufferId));
    if (it == g_pa_offline.end()) return nullptr;
    off = it->second;
  }
  return utf8ToJstring(env, off->storageKind());
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_audio_pipeline_AudioBufferNative_nativeOfflineFilePath(JNIEnv *env, jclass,
                                                                           jstring bufferId) {
  std::shared_ptr<PaOfflineEntry> off;
  {
    std::lock_guard<std::mutex> lock(g_pa_mutex);
    auto it = g_pa_offline.find(sherpaonnx::JStringToUtf8(env, bufferId));
    if (it == g_pa_offline.end()) return nullptr;
    off = it->second;
  }
  if (!off->mmapRegion || off->mmapRegion->filePath.empty()) return nullptr;
  return utf8ToJstring(env, off->mmapRegion->filePath);
}

}  // extern "C"
