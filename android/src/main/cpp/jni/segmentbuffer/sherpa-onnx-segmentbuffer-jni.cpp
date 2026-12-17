#include <jni.h>
#include "CodedSplit.h"
#include "jni/jni_coded.h"
#include "jni/jni_scoped_env.h"
#include "jni/jni_so_value.h"
#include "jni/jni_utf8.h"

#include "LiveSegmentAppendedJsValue.h"
#include "SegJson.h"
#include "SegmentLinkMapRegistry.h"
#include "SegmentRegistry.h"

#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace {

jstring utf8ToJstring(JNIEnv *env, const std::string &s) { return sherpaonnx::NewJStringUtf8(env, s); }

/**
 * Throws the coded failure of a segment registry call (`NativeCodedException`): its SEGMENT_*
 * code and message, or SEGMENT_INTERNAL_ERROR for an uncoded one.
 */
void throwSegmentError(JNIEnv *env, const std::string &error, const char *fallbackMessage) {
  so_throw_coded(env,
                 so_coded_error_of(error, {"SEGMENT_"}, "SEGMENT_INTERNAL_ERROR", fallbackMessage));
}

// Published once via seg_set_appended_emit_fn after JNI resolves the bridge.
std::mutex g_bridge_mutex;
JavaVM *g_vm = nullptr;
jclass g_bridge_class = nullptr;
jmethodID g_emit_from_native = nullptr;

void emitAppended(const std::string &bufferId, const SegRecord &rec, int segmentIndex,
                  int totalSegments) {
  sherpaonnx::ScopedJniEnv scoped(g_vm);
  JNIEnv *env = scoped.env();
  if (!env) return;
  const so::Value payload = sherpaonnx::events::BuildLiveSegmentAppendedValue(
      bufferId, rec, segmentIndex, totalSegments, sherpaonnx::events::PeekLiveSegmentAnnotation(rec.id),
      sherpaonnx::events::LiveEventNowMs());
  jobject jpayload = sherpaonnx::SoValueToJObject(env, payload);
  if (!jpayload) return;
  env->CallStaticVoidMethod(g_bridge_class, g_emit_from_native, jpayload);
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
  }
  env->DeleteLocalRef(jpayload);
}

void installAppendedEmitter(JNIEnv *env) {
  std::lock_guard<std::mutex> lock(g_bridge_mutex);
  if (g_bridge_class) return;
  jclass local = env->FindClass("com/sherpaonnx/segment/pipeline/SegmentBufferEventBridge");
  if (!local) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    return;
  }
  g_emit_from_native = env->GetStaticMethodID(local, "emitFromNative", "(Ljava/util/HashMap;)V");
  if (g_emit_from_native && env->GetJavaVM(&g_vm) == JNI_OK) {
    g_bridge_class = static_cast<jclass>(env->NewGlobalRef(local));
  }
  env->DeleteLocalRef(local);
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (g_bridge_class) seg_set_appended_emit_fn(&emitAppended);
}

}  // namespace

namespace {
// A failed registry call crosses as the coded error the shared registry reported
// (SEGMENT_LINK_MAP_NOT_FOUND, SEGMENT_LINK_INVALID), the same code iOS rejects with.
void throwLinkMapError(JNIEnv *env, const std::string &code, const std::string &message) {
  sherpaonnx::JniThrowCoded(env, code.empty() ? "SEGMENT_LINK_INTERNAL_ERROR" : code.c_str(),
                            message);
}
}  // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeInit(JNIEnv *env, jclass,
                                                                    jstring cacheDir) {
  seg_configure_cache_dir(sherpaonnx::JStringToUtf8(env, cacheDir));
  installAppendedEmitter(env);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeCreateEmptyOffline(
    JNIEnv *env, jclass, jstring sourceAudioBufferId) {
  std::string id, err;
  if (!seg_create_empty_offline(sherpaonnx::JStringToUtf8(env, sourceAudioBufferId), &id, &err)) return nullptr;
  return utf8ToJstring(env, id);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeCreateLive(
    JNIEnv *env, jclass, jstring sourceAudioBufferId, jint maxSegments, jstring spoolMode,
    jstring spoolPath, jboolean spoolTemporary, jlong spoolThresholdBytes,
    jboolean emitSegmentAppended, jlong segmentEventMinIntervalMs) {
  std::string id, err;
  if (!seg_create_live(sherpaonnx::JStringToUtf8(env, sourceAudioBufferId), maxSegments,
                       sherpaonnx::JStringToUtf8(env, spoolMode), sherpaonnx::JStringToUtf8(env, spoolPath),
                       spoolTemporary == JNI_TRUE, (int64_t)spoolThresholdBytes,
                       emitSegmentAppended == JNI_TRUE, (int64_t)segmentEventMinIntervalMs, &id,
                       &err)) {
    throwSegmentError(env, err, "Failed to create live segment buffer");
    return nullptr;
  }
  return utf8ToJstring(env, id);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeAppendSegment(
    JNIEnv *env, jclass, jstring liveId, jstring kind, jstring sourceAudioBufferId, jint startSample,
    jint endSample, jint sampleRate, jlong durationUs, jboolean hasConfidence, jdouble confidence,
    jstring payloadJson, jstring annotationReason, jstring annotationSource, jlong annotationCreatedAtMs,
    jboolean forceEmitAppended, jobjectArray outIds) {
  std::optional<SegAppendAnnotation> annotation;
  if (annotationReason && annotationSource) {
    annotation.emplace(SegAppendAnnotation{
        sherpaonnx::JStringToUtf8(env, annotationReason),
        sherpaonnx::JStringToUtf8(env, annotationSource), static_cast<int64_t>(annotationCreatedAtMs)});
  }
  std::string segId;
  int segIndex = -1;
  std::string err;
  bool ok = seg_live_append_segment(
      sherpaonnx::JStringToUtf8(env, liveId), sherpaonnx::JStringToUtf8(env, kind), sherpaonnx::JStringToUtf8(env, sourceAudioBufferId),
      startSample, endSample, sampleRate, static_cast<int64_t>(durationUs), hasConfidence == JNI_TRUE, confidence,
      sherpaonnx::JStringToUtf8(env, payloadJson), &segId, &segIndex, &err,
      annotation ? &*annotation : nullptr, forceEmitAppended == JNI_TRUE);
  if (!ok) {
    throwSegmentError(env, err, "appendSegment failed");
    return;
  }
  if (outIds && env->GetArrayLength(outIds) >= 2) {
    env->SetObjectArrayElement(outIds, 0, utf8ToJstring(env, segId));
    env->SetObjectArrayElement(outIds, 1, utf8ToJstring(env, std::to_string(segIndex)));
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeFinalizeLive(JNIEnv *env, jclass,
                                                                            jstring liveId) {
  std::string err;
  if (!seg_finalize_live(sherpaonnx::JStringToUtf8(env, liveId), &err)) {
    throwSegmentError(env, err, "finalize failed");
  }
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeRelease(JNIEnv *env, jclass,
                                                                       jstring bufferId) {
  return seg_release_buffer(sherpaonnx::JStringToUtf8(env, bufferId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeCreateOfflineFromLive(
    JNIEnv *env, jclass, jstring liveId, jstring mode) {
  std::string id, err;
  if (!seg_create_offline_from_live(sherpaonnx::JStringToUtf8(env, liveId), sherpaonnx::JStringToUtf8(env, mode), &id,
                                    &err)) {
    throwSegmentError(env, err, "createOfflineFromLive failed");
    return nullptr;
  }
  return utf8ToJstring(env, id);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativePopulateOfflineFromLive(
    JNIEnv *env, jclass, jstring offlineId, jstring liveId, jstring mode) {
  std::string err;
  if (!seg_populate_offline_from_live_if_empty(sherpaonnx::JStringToUtf8(env, offlineId),
                                               sherpaonnx::JStringToUtf8(env, liveId),
                                               sherpaonnx::JStringToUtf8(env, mode), &err)) {
    throwSegmentError(env, err, "populateOfflineFromLiveIfEmpty failed");
  }
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeIsLive(JNIEnv *env, jclass,
                                                                      jstring bufferId) {
  return seg_get_live_entry(sherpaonnx::JStringToUtf8(env, bufferId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeIsOffline(JNIEnv *env, jclass,
                                                                         jstring bufferId) {
  return seg_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeLiveSegmentCount(JNIEnv *env,
                                                                                jclass,
                                                                                jstring liveId) {
  auto live = seg_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  if (!live) return -1;
  std::lock_guard<std::mutex> lock(live->lock);
  return static_cast<jint>(live->segments.size());
}

/** The spooling mode the native create took (0 off, 1 auto, 2 on); -1 for an unknown id. */
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeLiveSpoolingMode(JNIEnv *env,
                                                                                jclass,
                                                                                jstring liveId) {
  auto live = seg_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  return live ? static_cast<jint>(live->spoolingMode) : -1;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeLiveState(JNIEnv *env, jclass,
                                                                         jstring liveId) {
  return seg_live_input_state(sherpaonnx::JStringToUtf8(env, liveId));
}

JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeLiveTotalSegmentsWritten(
    JNIEnv *env, jclass, jstring liveId) {
  auto live = seg_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  if (!live) return -1;
  std::lock_guard<std::mutex> lock(live->lock);
  return static_cast<jlong>(live->totalSegmentsWritten);
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeCreateSegmentCursor(
    JNIEnv *env, jclass, jstring liveId) {
  std::string err;
  return seg_live_create_cursor(sherpaonnx::JStringToUtf8(env, liveId), &err);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeDrainSegments(
    JNIEnv *env, jclass, jstring liveId, jint cursorId, jint maxCount) {
  int startIndex = -1;
  std::string err;
  auto records =
      seg_live_drain_segments(sherpaonnx::JStringToUtf8(env, liveId), cursorId, maxCount, &startIndex, &err);
  // Missing live buffer → null; unknown cursor / empty drain → envelope with empty segments.
  if (!err.empty() && records.empty() && startIndex < 0 &&
      err.find("SEGMENT_BUFFER_NOT_FOUND") != std::string::npos) {
    return nullptr;
  }
  std::string body = segment_records_to_json(records);
  // Inject absolute startIndex: {"startIndex":N,"segments":[...]}
  std::string out = "{\"startIndex\":";
  out += std::to_string(startIndex);
  out += ',';
  if (!body.empty() && body.front() == '{') {
    out.append(body.begin() + 1, body.end());
  } else {
    out += "\"segments\":[]}";
  }
  return utf8ToJstring(env, out);
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeReleaseSegmentCursor(
    JNIEnv *env, jclass, jstring liveId, jint cursorId) {
  auto live = seg_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  if (!live) return JNI_FALSE;
  seg_live_release_cursor(sherpaonnx::JStringToUtf8(env, liveId), cursorId);
  return JNI_TRUE;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeLiveSnapshotJson(
    JNIEnv *env, jclass, jstring liveId, jstring mode) {
  auto live = seg_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  if (!live) return nullptr;
  try {
    std::vector<SegRecord> records;
    const std::string m = sherpaonnx::JStringToUtf8(env, mode);
    if (m == "windowSnapshot") {
      records = live->snapshotWindow();
    } else {
      records = live->snapshotFullIfSpooled();
    }
    return utf8ToJstring(env, segment_records_to_json(records));
  } catch (...) {
    return nullptr;
  }
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeOfflineSegmentCount(
    JNIEnv *env, jclass, jstring offlineId) {
  return seg_offline_segment_count(sherpaonnx::JStringToUtf8(env, offlineId));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeOfflineSegmentsSlice(
    JNIEnv *env, jclass, jstring offlineId, jint start, jint maxCount) {
  const std::string id = sherpaonnx::JStringToUtf8(env, offlineId);
  if (!seg_get_offline_entry(id)) return nullptr;
  auto records = seg_offline_get_segments(id, start, maxCount);
  return utf8ToJstring(env, segment_records_to_json(records));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativeLiveSegmentsSlice(
    JNIEnv *env, jclass, jstring liveId, jint start, jint maxCount) {
  const std::string id = sherpaonnx::JStringToUtf8(env, liveId);
  if (!seg_get_live_entry(id)) return nullptr;
  auto records = seg_live_get_window_segments(id, start, maxCount);
  return utf8ToJstring(env, segment_records_to_json(records));
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_segment_pipeline_SegmentBufferNative_nativePopulateOffline(
    JNIEnv *env, jclass, jstring offlineId, jstring segmentsJson) {
  std::string err;
  auto records = segment_records_from_json(sherpaonnx::JStringToUtf8(env, segmentsJson));
  return seg_offline_populate(sherpaonnx::JStringToUtf8(env, offlineId), std::move(records), &err)
             ? JNI_TRUE : JNI_FALSE;
}

// --- Link map ---

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_core_SegmentLinkMapNative_nativeCreate(JNIEnv *env, jclass,
                                                                   jstring textBufferId,
                                                                   jstring audioBufferId) {
  std::string id, err, errCode;
  if (!slm_create(sherpaonnx::JStringToUtf8(env, textBufferId), sherpaonnx::JStringToUtf8(env, audioBufferId), &id, &err,
                  &errCode)) {
    return nullptr;
  }
  return utf8ToJstring(env, id);
}

JNIEXPORT jstring JNICALL Java_com_sherpaonnx_segment_core_SegmentLinkMapNative_nativeAddLink(
    JNIEnv *env, jclass, jstring linkMapId, jstring textSegmentId, jstring speechSegmentId,
    jstring linkType, jboolean hasConfidence, jfloat confidence, jstring metaJson) {
  PaSegmentLink link;
  std::string err, errCode;
  if (!slm_add_link(sherpaonnx::JStringToUtf8(env, linkMapId), sherpaonnx::JStringToUtf8(env, textSegmentId),
                    sherpaonnx::JStringToUtf8(env, speechSegmentId), sherpaonnx::JStringToUtf8(env, linkType),
                    hasConfidence == JNI_TRUE, confidence, sherpaonnx::JStringToUtf8(env, metaJson), &link,
                    &err, &errCode)) {
    throwLinkMapError(env, errCode, err);
    return nullptr;
  }
  // Return linkId; Kotlin fills the rest from args.
  return utf8ToJstring(env, link.linkId);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_segment_core_SegmentLinkMapNative_nativeRemoveLink(JNIEnv *env, jclass,
                                                                       jstring linkMapId,
                                                                       jstring linkId) {
  std::string err, errCode;
  if (!slm_remove_link(sherpaonnx::JStringToUtf8(env, linkMapId), sherpaonnx::JStringToUtf8(env, linkId), &err,
                       &errCode)) {
    throwLinkMapError(env, errCode, err);
  }
}

/** Throws SEGMENT_LINK_MAP_NOT_FOUND when the map is released or never existed. */
JNIEXPORT void JNICALL Java_com_sherpaonnx_segment_core_SegmentLinkMapNative_nativeRequire(
    JNIEnv *env, jclass, jstring linkMapId) {
  PaSegmentLinkMapInfo info;
  std::string err, errCode;
  if (!slm_get_info(sherpaonnx::JStringToUtf8(env, linkMapId), &info, &err, &errCode)) {
    throwLinkMapError(env, errCode, err);
  }
}

JNIEXPORT jint JNICALL Java_com_sherpaonnx_segment_core_SegmentLinkMapNative_nativeGetCount(
    JNIEnv *env, jclass, jstring linkMapId) {
  PaSegmentLinkMapInfo info;
  std::string err, errCode;
  if (!slm_get_info(sherpaonnx::JStringToUtf8(env, linkMapId), &info, &err, &errCode)) {
    throwLinkMapError(env, errCode, err);
    return -1;
  }
  return info.linkCount;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_segment_core_SegmentLinkMapNative_nativeRelease(JNIEnv *env, jclass,
                                                                    jstring linkMapId) {
  return slm_release(sherpaonnx::JStringToUtf8(env, linkMapId)) ? JNI_TRUE : JNI_FALSE;
}

}  // extern "C"
