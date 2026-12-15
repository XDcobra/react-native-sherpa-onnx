#include <jni.h>
#include "CodedSplit.h"
#include "jni/jni_coded.h"
#include "jni/jni_scoped_env.h"
#include "jni/jni_so_value.h"
#include "jni/jni_utf8.h"

#include "LiveTextEventsJsValue.h"
#include "TextRegistry.h"
#include "TxtSpatialSpanJson.h"
#include "TxtUtf16Codec.h"

#include <cstdio>
#include <sstream>
#include <mutex>
#include <string>
#include <vector>

namespace {

jstring utf8ToJstring(JNIEnv *env, const std::string &s) { return sherpaonnx::NewJStringUtf8(env, s); }

/**
 * Throws the coded failure of a text registry call (`NativeCodedException`): its TEXT_* code
 * and message, or TEXT_INTERNAL_ERROR for an uncoded one.
 */
void throwTextError(JNIEnv *env, const std::string &error, const char *fallbackMessage) {
  so_throw_coded(env, so_coded_error_of(error, {"TEXT_"}, "TEXT_INTERNAL_ERROR", fallbackMessage));
}

jstring contentUtf8ToJstring(JNIEnv *env, const std::string &s) {
  std::vector<uint16_t> units = txt_utf16_from_utf8(s);
  if (units.empty()) {
    return env->NewString(nullptr, 0);
  }
  return env->NewString(reinterpret_cast<const jchar *>(units.data()), (jsize)units.size());
}

/** NewString from UTF-16 units (no UTF-8 intermediate).
 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (D-A2). */
jstring utf16UnitsToJstring(JNIEnv *env, const std::vector<uint16_t> &units) {
  if (units.empty()) {
    return env->NewString(nullptr, 0);
  }
  return env->NewString(reinterpret_cast<const jchar *>(units.data()), (jsize)units.size());
}

void appendJsonEscaped(std::ostringstream &out, const std::string &s) {
  out << '"';
  for (unsigned char c : s) {
    switch (c) {
      case '"':
        out << "\\\"";
        break;
      case '\\':
        out << "\\\\";
        break;
      case '\b':
        out << "\\b";
        break;
      case '\f':
        out << "\\f";
        break;
      case '\n':
        out << "\\n";
        break;
      case '\r':
        out << "\\r";
        break;
      case '\t':
        out << "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out << buf;
        } else {
          out << static_cast<char>(c);
        }
        break;
    }
  }
  out << '"';
}

std::string segmentsToJson(const std::vector<TextSegment> &segments) {
  std::ostringstream out;
  out << '[';
  for (size_t i = 0; i < segments.size(); ++i) {
    if (i > 0) out << ',';
    const TextSegment &seg = segments[i];
    out << '{';
    out << "\"text\":";
    appendJsonEscaped(out, seg.text);
    out << ",\"source\":";
    appendJsonEscaped(out, seg.source);
    out << ",\"segmentIndex\":" << seg.segmentIndex;
    out << ",\"metaJson\":";
    appendJsonEscaped(out, seg.metaJson);
    out << ",\"tokens\":[";
    for (size_t t = 0; t < seg.tokens.size(); ++t) {
      if (t > 0) out << ',';
      appendJsonEscaped(out, seg.tokens[t]);
    }
    out << "],\"timestampsUs\":[";
    for (size_t t = 0; t < seg.timestamps.size(); ++t) {
      if (t > 0) out << ',';
      out << seg.timestamps[t];
    }
    out << "]";
    if (seg.startTimeUs >= 0) out << ",\"startTimeUs\":" << seg.startTimeUs;
    out << "}";
  }
  out << ']';
  return out.str();
}

std::vector<std::string> jstringArrayToContentUtf8(JNIEnv *env, jobjectArray arr) {
  std::vector<std::string> out;
  if (!arr) return out;
  const jsize n = env->GetArrayLength(arr);
  out.reserve((size_t)n);
  for (jsize i = 0; i < n; ++i) {
    auto js = (jstring)env->GetObjectArrayElement(arr, i);
    out.push_back(sherpaonnx::JStringToUtf8(env, js));
    if (js) env->DeleteLocalRef(js);
  }
  return out;
}

/** Token times in µs (Kotlin `LongArray`). */
std::vector<int64_t> jlongArrayToVector(JNIEnv *env, jlongArray arr) {
  std::vector<int64_t> out;
  if (!arr) return out;
  const jsize n = env->GetArrayLength(arr);
  std::vector<jlong> raw((size_t)n);
  if (n > 0) {
    env->GetLongArrayRegion(arr, 0, n, raw.data());
  }
  out.assign(raw.begin(), raw.end());
  return out;
}

// pipelineLiveTextPartial: the shared C++ gates the interval and calls this; the payload is the
// shared builder's, delivered to LiveTextPartialDelivery.emitFromNative.
// The three globals are written by nativeSetPartialEmitter (module thread) and read by every
// text-writer thread: all access is under g_partial_mutex. The global class ref is kept for the
// process lifetime on purpose (releasing it on uninstall would race an in-flight emitter, and the
// class is one per process).
std::mutex g_partial_mutex;
JavaVM *g_partial_vm = nullptr;
jclass g_partial_class = nullptr;
jmethodID g_partial_emit = nullptr;

void emitPartialToKotlin(const std::string &bufferId, const char *source, int utf16Length,
                         int64_t revision) {
  JavaVM *vm = nullptr;
  jclass cls = nullptr;
  jmethodID emit = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_partial_mutex);
    vm = g_partial_vm;
    cls = g_partial_class;
    emit = g_partial_emit;
  }
  if (!vm || !cls || !emit) return;
  sherpaonnx::ScopedJniEnv scoped(vm);
  JNIEnv *env = scoped.env();
  if (!env) return;
  const so::Value payload = sherpaonnx::events::BuildLiveTextPartialValue(
      bufferId, source ? source : "unknown", utf16Length, revision);
  jobject jpayload = sherpaonnx::SoValueToJObject(env, payload);
  if (!jpayload) return;
  env->CallStaticVoidMethod(cls, emit, jpayload);
  if (env->ExceptionCheck()) env->ExceptionClear();
  env->DeleteLocalRef(jpayload);
}

}  // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeSetPartialEmitter(JNIEnv *env, jclass,
                                                                         jboolean enabled) {
  if (enabled != JNI_TRUE) {
    txt_set_partial_emit_fn(nullptr);
    return;
  }
  std::lock_guard<std::mutex> lock(g_partial_mutex);
  if (!g_partial_class) {
    JavaVM *vm = nullptr;
    env->GetJavaVM(&vm);
    jclass local = env->FindClass("com/sherpaonnx/textbuffer/LiveTextPartialDelivery");
    if (!local) {
      if (env->ExceptionCheck()) env->ExceptionClear();
      return;
    }
    jmethodID method = env->GetStaticMethodID(local, "emitFromNative", "(Ljava/util/HashMap;)V");
    if (!method) {
      if (env->ExceptionCheck()) env->ExceptionClear();
      env->DeleteLocalRef(local);
      return;
    }
    jclass global = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    if (!global) return;
    g_partial_vm = vm;
    g_partial_emit = method;
    g_partial_class = global;
  }
  txt_set_partial_emit_fn(&emitPartialToKotlin);
}

// The JS payload of pipelineLiveTextSegmentAppended (a java.util.HashMap, or null when it cannot
// be built): the shared builder, converted once.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeBuildSegmentAppendedPayload(
    JNIEnv *env, jclass, jstring liveBufferId, jstring source, jint segmentIndex,
    jint utf16Length, jint totalSegments) {
  const so::Value payload = sherpaonnx::events::BuildLiveTextSegmentAppendedValue(
      sherpaonnx::JStringToUtf8(env, liveBufferId), sherpaonnx::JStringToUtf8(env, source),
      segmentIndex, utf16Length, totalSegments);
  return sherpaonnx::SoValueToJObject(env, payload);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeInit(JNIEnv *env, jclass, jstring cacheDir) {
  txt_configure_cache_dir(sherpaonnx::JStringToUtf8(env, cacheDir));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeCreateEmptyOffline(JNIEnv *env, jclass) {
  std::string id, err;
  if (!txt_create_empty_offline(&id, &err)) return nullptr;
  return utf8ToJstring(env, id);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeCreateOfflineFromText(
    JNIEnv *env, jclass, jstring text, jstring lang, jstring emotion, jstring event) {
  std::string id, err;
  if (!txt_create_offline_from_text(sherpaonnx::JStringToUtf8(env, text), sherpaonnx::JStringToUtf8(env, lang),
                                    sherpaonnx::JStringToUtf8(env, emotion),
                                    sherpaonnx::JStringToUtf8(env, event), &id, &err)) {
    return nullptr;
  }
  return utf8ToJstring(env, id);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeCreateLive(
    JNIEnv *env, jclass, jint windowMaxChars, jint maxSegments, jboolean emitPartial,
    jlong partialMinIntervalMs, jstring spoolMode, jstring spoolPath, jboolean spoolTemporary,
    jlong spoolThresholdBytes) {
  std::string id, err;
  if (!txt_create_live(windowMaxChars, maxSegments, emitPartial == JNI_TRUE,
                       (int64_t)partialMinIntervalMs, sherpaonnx::JStringToUtf8(env, spoolMode),
                       sherpaonnx::JStringToUtf8(env, spoolPath), spoolTemporary == JNI_TRUE,
                       (int64_t)spoolThresholdBytes, &id, &err)) {
    throwTextError(env, err, "Failed to create live text buffer");
    return nullptr;
  }
  return utf8ToJstring(env, id);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeCreateLiveFromOffline(
    JNIEnv *env, jclass, jstring offlineBufferId, jint windowMaxChars, jint maxSegments,
    jboolean emitPartial, jlong partialMinIntervalMs, jstring spoolMode, jstring spoolPath,
    jboolean spoolTemporary) {
  std::string id, code, msg;
  if (!txt_create_live_from_offline(
          sherpaonnx::JStringToUtf8(env, offlineBufferId), windowMaxChars, maxSegments,
          emitPartial == JNI_TRUE, (int64_t)partialMinIntervalMs, sherpaonnx::JStringToUtf8(env, spoolMode),
          sherpaonnx::JStringToUtf8(env, spoolPath), spoolTemporary == JNI_TRUE, &id, &code, &msg)) {
    sherpaonnx::JniThrowCoded(env, code.empty() ? "TEXT_INTERNAL_ERROR" : code.c_str(),
                              msg.empty() ? "Failed to create live text buffer from offline" : msg);
    return nullptr;
  }
  return utf8ToJstring(env, id);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeWritePartial(JNIEnv *env, jclass,
                                                                      jstring liveId,
                                                                      jstring text) {
  std::string err;
  if (!txt_write_partial(sherpaonnx::JStringToUtf8(env, liveId), sherpaonnx::JStringToUtf8(env, text), &err)) {
    throwTextError(env, err, "writePartial failed");
  }
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeAppendText(JNIEnv *env, jclass,
                                                                    jstring liveId, jstring text) {
  std::string err;
  if (!txt_append_text(sherpaonnx::JStringToUtf8(env, liveId), sherpaonnx::JStringToUtf8(env, text), &err)) {
    throwTextError(env, err, "appendText failed");
  }
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeCommitSegment(
    JNIEnv *env, jclass, jstring liveId, jstring text, jobjectArray tokens, jlongArray timestampsUs,
    jstring source, jstring metaJson, jlong startTimeUs) {
  std::string err;
  const int index = txt_commit_segment(
      sherpaonnx::JStringToUtf8(env, liveId), sherpaonnx::JStringToUtf8(env, text),
      jstringArrayToContentUtf8(env, tokens), jlongArrayToVector(env, timestampsUs),
      sherpaonnx::JStringToUtf8(env, source), sherpaonnx::JStringToUtf8(env, metaJson),
      static_cast<int64_t>(startTimeUs), &err);
  if (index < 0) throwTextError(env, err, "commitSegment failed");
  return index;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeSnapshotText(JNIEnv *env, jclass,
                                                                      jstring liveId) {
  auto live = txt_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  std::string text, err;
  if (!txt_live_snapshot_text(live, &text, &err)) return nullptr;
  return contentUtf8ToJstring(env, text);
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeLiveRevision(JNIEnv *env, jclass,
                                                                      jstring liveId) {
  auto live = txt_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  return live ? live->revision.load() : -1;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeCreateSegmentCursor(JNIEnv *env, jclass,
                                                                             jstring liveId) {
  auto live = txt_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  if (!live) return -1;
  return live->createSegmentCursor();
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeDrainSegments(JNIEnv *env, jclass,
                                                                       jstring liveId,
                                                                       jint cursorId,
                                                                       jint maxCount) {
  auto live = txt_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  if (!live) return nullptr;
  auto segs = live->drainSegments(cursorId, maxCount);
  return contentUtf8ToJstring(env, segmentsToJson(segs));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeGetSegments(JNIEnv *env, jclass,
                                                                     jstring liveId,
                                                                     jint startIndex,
                                                                     jint maxCount) {
  auto live = txt_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  if (!live) return nullptr;
  auto segs = live->getSegments(startIndex, maxCount);
  return contentUtf8ToJstring(env, segmentsToJson(segs));
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeReleaseSegmentCursor(JNIEnv *env, jclass,
                                                                              jstring liveId,
                                                                              jint cursorId) {
  auto live = txt_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  if (!live) return JNI_FALSE;
  live->releaseSegmentCursor(cursorId);
  return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeFinalizeLive(JNIEnv *env, jclass,
                                                                      jstring liveId) {
  std::string err;
  if (!txt_finalize_live(sherpaonnx::JStringToUtf8(env, liveId), &err)) {
    throwTextError(env, err, "finalize failed");
  }
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeRelease(JNIEnv *env, jclass,
                                                                 jstring bufferId) {
  return txt_release_buffer(sherpaonnx::JStringToUtf8(env, bufferId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeReadOfflineText(JNIEnv *env, jclass,
                                                                         jstring bufferId) {
  std::string text, err;
  if (!txt_read_offline_text(sherpaonnx::JStringToUtf8(env, bufferId), &text, &err)) return nullptr;
  return contentUtf8ToJstring(env, text);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeReadOfflineTextSlice(
    JNIEnv *env, jclass, jstring bufferId, jint utf16Start, jint maxUtf16) {
  std::vector<uint16_t> units;
  std::string err;
  if (!txt_copy_offline_text_utf16_units(sherpaonnx::JStringToUtf8(env, bufferId), utf16Start, maxUtf16, &units,
                                         &err)) {
    return nullptr;
  }
  return utf16UnitsToJstring(env, units);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeSnapshotTextSlice(
    JNIEnv *env, jclass, jstring liveId, jint utf16Start, jint maxUtf16) {
  std::vector<uint16_t> units;
  std::string err;
  if (!txt_copy_live_snapshot_utf16_units(sherpaonnx::JStringToUtf8(env, liveId), utf16Start, maxUtf16, &units,
                                          &err)) {
    return nullptr;
  }
  return utf16UnitsToJstring(env, units);
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativePopulateIfEmpty(
    JNIEnv *env, jclass, jstring bufferId, jstring text, jobjectArray tokens,
    jlongArray timestampsUs, jlongArray durationsUs, jstring lang, jstring emotion, jstring event,
    jstring spatialSpansJson) {
  std::vector<TxtSpatialSpan> spans;
  const std::string spansRaw = sherpaonnx::JStringToUtf8(env, spatialSpansJson);
  if (!spansRaw.empty() && !txt_span_json::decode(spansRaw, &spans)) {
    return JNI_FALSE;
  }
  std::string err;
  return txt_populate_offline_if_empty(
             sherpaonnx::JStringToUtf8(env, bufferId), sherpaonnx::JStringToUtf8(env, text),
             jstringArrayToContentUtf8(env, tokens), jlongArrayToVector(env, timestampsUs),
             jlongArrayToVector(env, durationsUs), sherpaonnx::JStringToUtf8(env, lang),
             sherpaonnx::JStringToUtf8(env, emotion), sherpaonnx::JStringToUtf8(env, event), spans, &err)
             ? JNI_TRUE
             : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineTokensSlice(JNIEnv *env, jclass,
                                                                            jstring bufferId,
                                                                            jint start,
                                                                            jint maxCount) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  if (!off) return nullptr;
  return contentUtf8ToJstring(env, txt_span_json::encodeTokensSlice(off->tokens, start, maxCount));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineTimestampsSlice(
    JNIEnv *env, jclass, jstring bufferId, jint start, jint maxCount) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  if (!off) return nullptr;
  return contentUtf8ToJstring(env, txt_span_json::encodeInt64Slice(off->timestamps, start, maxCount));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineDurationsSlice(
    JNIEnv *env, jclass, jstring bufferId, jint start, jint maxCount) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  if (!off) return nullptr;
  return contentUtf8ToJstring(env, txt_span_json::encodeInt64Slice(off->durations, start, maxCount));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineSpatialSpansSlice(
    JNIEnv *env, jclass, jstring bufferId, jint start, jint maxCount) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  if (!off) return nullptr;
  return contentUtf8ToJstring(env, txt_span_json::encodeSlice(off->spatialSpans, start, maxCount));
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineTokenCount(JNIEnv *env, jclass,
                                                                           jstring bufferId) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  return off ? off->tokenCount() : -1;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineTimestampCount(JNIEnv *env, jclass,
                                                                               jstring bufferId) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  return off ? off->timestampCount() : -1;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineDurationCount(JNIEnv *env, jclass,
                                                                              jstring bufferId) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  return off ? off->durationCount() : -1;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineSpatialSpanCount(
    JNIEnv *env, jclass, jstring bufferId) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  return off ? off->spatialSpanCount() : -1;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineLang(JNIEnv *env, jclass,
                                                                     jstring bufferId) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  if (!off) return nullptr;
  return contentUtf8ToJstring(env, off->lang);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineEmotion(JNIEnv *env, jclass,
                                                                        jstring bufferId) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  if (!off) return nullptr;
  return contentUtf8ToJstring(env, off->emotion);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineEvent(JNIEnv *env, jclass,
                                                                      jstring bufferId) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  if (!off) return nullptr;
  return contentUtf8ToJstring(env, off->event);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeCreateOfflineFromLive(
    JNIEnv *env, jclass, jstring liveId, jstring mode) {
  std::string id, err;
  if (!txt_create_offline_from_live(sherpaonnx::JStringToUtf8(env, liveId), sherpaonnx::JStringToUtf8(env, mode), &id,
                                    &err)) {
    throwTextError(env, err, "createOfflineFromLive failed");
    return nullptr;
  }
  return utf8ToJstring(env, id);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeLiveSnapshot(JNIEnv *env, jclass,
                                                                      jstring liveId) {
  auto live = txt_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  if (!live) return nullptr;
  try {
    return contentUtf8ToJstring(env, live->snapshotFullTextIfSpooled());
  } catch (...) {
    try {
      return contentUtf8ToJstring(env, live->snapshotText());
    } catch (...) {
      return nullptr;
    }
  }
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeIsOffline(JNIEnv *env, jclass,
                                                                   jstring bufferId) {
  return txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeIsLive(JNIEnv *env, jclass,
                                                                jstring bufferId) {
  return txt_get_live_entry(sherpaonnx::JStringToUtf8(env, bufferId)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflineUtf16Length(JNIEnv *env, jclass,
                                                                            jstring bufferId) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  return off ? off->utf16Length() : -1;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeLiveState(JNIEnv *env, jclass,
                                                                   jstring liveId) {
  return txt_live_input_state(sherpaonnx::JStringToUtf8(env, liveId));
}

/** The spooling mode the native create took (0 off, 1 auto, 2 on); -1 for an unknown id. */
JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeLiveSpoolingMode(JNIEnv *env, jclass,
                                                                          jstring liveId) {
  auto live = txt_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  return live ? static_cast<jint>(live->spoolingMode) : -1;
}

JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeLiveTotalChars(JNIEnv *env, jclass,
                                                                        jstring liveId) {
  auto live = txt_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  return live ? (jlong)live->totalCharsWritten : -1;
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeLiveSegmentCount(JNIEnv *env, jclass,
                                                                          jstring liveId) {
  auto live = txt_get_live_entry(sherpaonnx::JStringToUtf8(env, liveId));
  return live ? live->segmentCount() : -1;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_text_pipeline_TextBufferNative_nativeOfflinePopulated(JNIEnv *env, jclass,
                                                                          jstring bufferId) {
  auto off = txt_get_offline_entry(sherpaonnx::JStringToUtf8(env, bufferId));
  return off && off->populated ? JNI_TRUE : JNI_FALSE;
}

}  // extern "C"
