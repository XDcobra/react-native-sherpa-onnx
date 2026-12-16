/**
 * JNI facade for the shared SegEngine (attach / detach / info / offline / flush).
 * Policy is a JSON object built in Kotlin from the TurboModule ReadableMap.
 */
#include "../../common/SoJson.h"
#include "../../common/SoJsonEscape.h"
#include <android/log.h>
#include "jni/jni_scoped_env.h"
#include "jni/jni_so_value.h"
#include "jni/jni_utf8.h"
#include <jni.h>
#include "CodedSplit.h"

#include "LiveSegmentAppendedJsValue.h"
#include "SegEngine.h"
#include "SegmentRegistry.h"

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#define SEG_ENGINE_JNI_TAG "SherpaOnnx:segengine"

namespace {

JavaVM *g_vm = nullptr;
jclass g_bridge_class = nullptr;
jmethodID g_emit_from_native = nullptr;

jstring utf8ToJstring(JNIEnv *env, const std::string &s) { return sherpaonnx::NewJStringUtf8(env, s); }

int jsonInt(const so::JsonValue *v, int fallback) {
  if (v) v->readInt(fallback);
  return fallback;
}

double jsonDouble(const so::JsonValue *v, double fallback) {
  return v && v->isNumber() ? v->number : fallback;
}

bool policyFromJson(const std::string &json, SegEnginePolicy *out, std::string *error) {
  if (!out) return false;
  if (json.empty() || json == "null") return true;
  const auto parsed = so::ParseJson(json);
  if (!parsed.ok || !parsed.value.isObject()) {
    if (error) *error = parsed.ok ? "policy JSON must be an object" : parsed.message();
    return false;
  }
  const auto& root = parsed.value;
  if (const so::JsonValue *v = root.find("evaluator")) {
    if (v->isString()) out->evaluator = v->string;
    else if (!v->isNull()) {
      if (error) *error = "evaluator must be a string";
      return false;
    }
  }
  out->maxLengthChars = jsonInt(root.find("maxLengthChars"), out->maxLengthChars);
  if (const so::JsonValue *v = root.find("sentenceBoundary")) {
    if (v->isBool()) out->sentenceBoundary = v->boolean;
  }
  if (const so::JsonValue *v = root.find("sentenceBoundaryChars")) {
    if (v->isNull()) {
      // keep default
    } else if (!v->isArray()) {
      if (error) *error = "sentenceBoundaryChars must be an array of strings";
      return false;
    } else {
      out->sentenceBoundaryChars.clear();
      for (const auto &item : v->array) {
        if (!item.isString()) {
          if (error) *error = "sentenceBoundaryChars must only contain strings";
          return false;
        }
        if (!item.string.empty()) out->sentenceBoundaryChars.push_back(item.string);
      }
    }
  }
  out->silenceThresholdMs = jsonInt(root.find("silenceThresholdMs"), out->silenceThresholdMs);
  out->energyThresholdDb = jsonDouble(root.find("energyThresholdDb"), out->energyThresholdDb);
  out->minSegmentMs = jsonInt(root.find("minSegmentMs"), out->minSegmentMs);
  out->maxSegmentMs = jsonInt(root.find("maxSegmentMs"), out->maxSegmentMs);
  out->hangoverMs = jsonInt(root.find("hangoverMs"), out->hangoverMs);
  out->checkpointIntervalMs = jsonInt(root.find("checkpointIntervalMs"), out->checkpointIntervalMs);
  if (const so::JsonValue *v = root.find("punctuationInstanceId")) {
    if (v->isString()) out->punctuationInstanceId = v->string;
  }
  if (const so::JsonValue *v = root.find("modelPath")) {
    if (v->isString()) out->modelPath = v->string;
    else if (v->isObject()) {
      if (const so::JsonValue *path = v->find("path")) {
        if (path->isString()) out->modelPath = path->string;
      }
    }
  }
  if (const so::JsonValue *v = root.find("modelType")) {
    if (v->isString()) out->modelType = v->string;
  }
  out->vadThreshold = jsonDouble(root.find("vadThreshold"), out->vadThreshold);
  out->vadMinSpeechMs = jsonInt(root.find("vadMinSpeechMs"), out->vadMinSpeechMs);
  out->vadMinSilenceMs = jsonInt(root.find("vadMinSilenceMs"), out->vadMinSilenceMs);
  if (const so::JsonValue *v = root.find("provider")) {
    if (v->isString() && !v->string.empty()) out->provider = v->string;
  }
  out->windowShiftRatio = jsonDouble(root.find("windowShiftRatio"), out->windowShiftRatio);
  // Policy keys are ms; the engine policy keeps seconds (pyannote runtime).
  out->minDurationOn =
      jsonDouble(root.find("minDurationOnMs"), out->minDurationOn * 1000.0) / 1000.0;
  out->minDurationOff =
      jsonDouble(root.find("minDurationOffMs"), out->minDurationOff * 1000.0) / 1000.0;
  return true;
}

std::string policyToJson(const SegEnginePolicy &p) {
  std::string j = "{";
  j += "\"evaluator\":\"" + so::SoJsonEscape(p.evaluator) + "\"";
  j += ",\"maxLengthChars\":" + std::to_string(p.maxLengthChars);
  j += std::string(",\"sentenceBoundary\":") + (p.sentenceBoundary ? "true" : "false");
  if (!p.sentenceBoundaryChars.empty()) {
    j += ",\"sentenceBoundaryChars\":[";
    for (size_t i = 0; i < p.sentenceBoundaryChars.size(); ++i) {
      if (i) j += ",";
      j += "\"" + so::SoJsonEscape(p.sentenceBoundaryChars[i]) + "\"";
    }
    j += "]";
  }
  j += ",\"silenceThresholdMs\":" + std::to_string(p.silenceThresholdMs);
  j += ",\"energyThresholdDb\":" + std::to_string(p.energyThresholdDb);
  j += ",\"minSegmentMs\":" + std::to_string(p.minSegmentMs);
  j += ",\"maxSegmentMs\":" + std::to_string(p.maxSegmentMs);
  j += ",\"hangoverMs\":" + std::to_string(p.hangoverMs);
  j += ",\"checkpointIntervalMs\":" + std::to_string(p.checkpointIntervalMs);
  j += ",\"punctuationInstanceId\":\"" + so::SoJsonEscape(p.punctuationInstanceId) + "\"";
  j += ",\"modelPath\":\"" + so::SoJsonEscape(p.modelPath) + "\"";
  j += ",\"modelType\":\"" + so::SoJsonEscape(p.modelType) + "\"";
  j += ",\"vadThreshold\":" + std::to_string(p.vadThreshold);
  j += ",\"vadMinSpeechMs\":" + std::to_string(p.vadMinSpeechMs);
  j += ",\"vadMinSilenceMs\":" + std::to_string(p.vadMinSilenceMs);
  j += ",\"windowShiftRatio\":" + std::to_string(p.windowShiftRatio);
  j += ",\"minDurationOnMs\":" + std::to_string(p.minDurationOn * 1000.0);
  j += ",\"minDurationOffMs\":" + std::to_string(p.minDurationOff * 1000.0);
  j += "}";
  return j;
}

std::string infoToJson(const SegEngineInfoSnapshot &info) {
  std::string j = "{\"engineId\":\"" + so::SoJsonEscape(info.engineId) + "\"";
  j += ",\"attachedBufferId\":\"" + so::SoJsonEscape(info.attachedBufferId) + "\"";
  j += ",\"domain\":\"" + so::SoJsonEscape(info.domain) + "\"";
  j += ",\"state\":\"" + so::SoJsonEscape(info.state) + "\"";
  j += ",\"totalSegmentsCommitted\":" + std::to_string(info.totalSegmentsCommitted);
  j += ",\"lastSegmentId\":\"" + so::SoJsonEscape(info.lastSegmentId) + "\"";
  j += ",\"segmentBufferId\":\"" + so::SoJsonEscape(info.segmentBufferId) + "\"";
  j += ",\"policy\":" + policyToJson(info.policy);
  j += "}";
  return j;
}

std::string okInfo(const SegEngineInfoSnapshot &info) {
  return std::string("{\"ok\":true,\"info\":") + infoToJson(info) + "}";
}

// `reportKnown`: the failure came from the init of the policy's VAD model; `report` is then its
// provider report (JSON, "" when no attempt list ran) and goes out as a string the bridge parses.
std::string failJson(const std::string &code, const std::string &message, bool reportKnown = false,
                     const std::string &report = std::string()) {
  std::string msg = message;
  const std::string prefix = code + ": ";
  if (!code.empty() && msg.compare(0, prefix.size(), prefix) == 0) {
    msg = msg.substr(prefix.size());
  }
  std::string out = std::string("{\"ok\":false,\"code\":\"") + so::SoJsonEscape(code) +
                    "\",\"message\":\"" + so::SoJsonEscape(msg) + "\"";
  if (reportKnown) out += ",\"report\":\"" + so::SoJsonEscape(report) + "\"";
  return out + "}";
}

// Whether the failure is a failed init of the policy's VAD model (SegEngine.cpp
// seg_init_vad_runtime): then it carries `userInfo.attempts` (empty before the first attempt).
// VAD_PROVIDER_FAILED is an init failure only when the ladder ran (a run failure has no report).
bool isVadInitFailure(const std::string &code, const std::string &report) {
  if (code == "VAD_PROVIDER_FAILED") return !report.empty();
  return code == "VAD_OUT_OF_MEMORY" || code == "SEGMENTATION_POLICY_MODEL_UNAVAILABLE";
}

bool ensureBridge(JNIEnv *env) {
  if (g_emit_from_native && g_bridge_class) return true;
  if (!g_vm) {
    env->GetJavaVM(&g_vm);
  }
  jclass local = env->FindClass("com/sherpaonnx/segment/pipeline/SegmentBufferEventBridge");
  if (!local) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    __android_log_print(ANDROID_LOG_ERROR, SEG_ENGINE_JNI_TAG,
                        "FindClass SegmentBufferEventBridge failed");
    return false;
  }
  g_bridge_class = static_cast<jclass>(env->NewGlobalRef(local));
  env->DeleteLocalRef(local);
  if (!g_bridge_class) return false;
  g_emit_from_native = env->GetStaticMethodID(
      g_bridge_class, "emitFromNative",
      "(Ljava/util/HashMap;)V");
  if (!g_emit_from_native) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    __android_log_print(ANDROID_LOG_ERROR, SEG_ENGINE_JNI_TAG, "GetStaticMethodID emitFromNative failed");
    return false;
  }
  return true;
}

// A committed segment of the segmentation engine: the shared builder decides the JS payload, the
// bridge delivers it (SegmentBufferEventBridge.emitFromNative -> the module's emitter).
void emitAppended(const std::string &bufferId, const SegRecord &rec, int segmentIndex,
                  int totalSegments) {
  sherpaonnx::ScopedJniEnv scoped(g_vm);
  JNIEnv *env = scoped.env();
  if (!env) return;
  if (!ensureBridge(env)) return;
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

void installSpeechEmitter(const std::string &segmentBufferId) {
  if (segmentBufferId.empty()) return;
  auto entry = seg_get_live_entry(segmentBufferId);
  if (!entry) return;
  entry->segmentAppendedEmitter = emitAppended;
}

std::string offlineResultJson(bool textDomain, const std::string &sourceBufferId,
                              const std::string &outBufferId, int segmentCount,
                              const std::vector<SegOfflineTextSegment> &segments) {
  std::string j = "{\"ok\":true,\"bufferId\":\"" +
                  so::SoJsonEscape(textDomain ? sourceBufferId : outBufferId) + "\"";
  j += std::string(",\"kind\":\"") + (textDomain ? "offlineTextBuffer" : "offlineSegmentBuffer") +
       "\"";
  j += ",\"state\":\"immutable\"";
  j += ",\"segmentCount\":" + std::to_string(segmentCount);
  if (!textDomain) {
    j += ",\"sourceAudioBufferId\":\"" + so::SoJsonEscape(sourceBufferId) + "\"";
  }
  if (textDomain) {
    j += ",\"segments\":[";
    for (size_t i = 0; i < segments.size(); ++i) {
      const auto &s = segments[i];
      if (i) j += ",";
      j += "{\"segmentId\":\"" + so::SoJsonEscape(s.segmentId) + "\"";
      j += ",\"startOffset\":" + std::to_string(s.startOffset);
      j += ",\"endOffset\":" + std::to_string(s.endOffset);
      j += ",\"reason\":\"" + so::SoJsonEscape(s.reason) + "\"";
      j += ",\"source\":\"" + so::SoJsonEscape(s.source) + "\"";
      j += ",\"text\":\"" + so::SoJsonEscape(s.text) + "\"}";
    }
    j += "]";
  }
  j += "}";
  return j;
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_engine_SegmentationEngineNative_nativeAttach(JNIEnv *env, jclass,
                                                                        jstring bufferId,
                                                                        jstring domain,
                                                                        jstring policyJson) {
  env->GetJavaVM(&g_vm);
  ensureBridge(env);
  SegEnginePolicy policy;
  std::string policyError;
  if (!policyFromJson(sherpaonnx::JStringToUtf8(env, policyJson), &policy, &policyError)) {
    return utf8ToJstring(env, failJson("SEGMENTATION_POLICY_INVALID", policyError));
  }
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  std::string report;
  if (!seg_engine_attach(sherpaonnx::JStringToUtf8(env, bufferId), sherpaonnx::JStringToUtf8(env, domain), policy, &info,
                         &code, &error, &report)) {
    return utf8ToJstring(env, failJson(code.empty() ? "SEGMENT_INTERNAL_ERROR" : code,
                                       error.empty() ? "attach failed" : error,
                                       isVadInitFailure(code, report), report));
  }
  installSpeechEmitter(info.segmentBufferId);
  return utf8ToJstring(env, okInfo(info));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_engine_SegmentationEngineNative_nativeDetach(JNIEnv *env, jclass,
                                                                        jstring engineId,
                                                                        jboolean flushFinal) {
  std::string error;
  if (!seg_engine_detach(sherpaonnx::JStringToUtf8(env, engineId), flushFinal == JNI_TRUE, &error)) {
    const SoCodedError coded = so_coded_error_of(error, {"SEGMENTATION_", "SEGMENT_"},
                                                 "SEGMENTATION_ENGINE_DETACHED",
                                                 "Segmentation engine not found");
    return utf8ToJstring(env, failJson(coded.code(), coded.message()));
  }
  return utf8ToJstring(env, "{\"ok\":true}");
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_engine_SegmentationEngineNative_nativeGetInfo(JNIEnv *env, jclass,
                                                                         jstring engineId) {
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  if (!seg_engine_get_info(sherpaonnx::JStringToUtf8(env, engineId), &info, &code, &error)) {
    return utf8ToJstring(env, failJson(code.empty() ? "SEGMENTATION_ENGINE_DETACHED" : code,
                                       error.empty() ? "engine not found" : error));
  }
  return utf8ToJstring(env, okInfo(info));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_engine_SegmentationEngineNative_nativeSegmentOffline(
    JNIEnv *env, jclass, jstring bufferId, jstring domain, jstring policyJson) {
  SegEnginePolicy policy;
  std::string policyError;
  if (!policyFromJson(sherpaonnx::JStringToUtf8(env, policyJson), &policy, &policyError)) {
    return utf8ToJstring(env, failJson("SEGMENTATION_POLICY_INVALID", policyError));
  }
  const std::string bid = sherpaonnx::JStringToUtf8(env, bufferId);
  const std::string domainRaw = sherpaonnx::JStringToUtf8(env, domain);
  std::vector<SegOfflineTextSegment> segments;
  std::string outId;
  int count = 0;
  std::string code;
  std::string error;
  std::string report;
  if (!seg_engine_segment_offline(bid, domainRaw, policy, &segments, &outId, &count, &code,
                                  &error, &report)) {
    return utf8ToJstring(env, failJson(code.empty() ? "SEGMENT_INTERNAL_ERROR" : code,
                                       error.empty() ? "segment offline failed" : error,
                                       isVadInitFailure(code, report), report));
  }
  std::string domainLower = domainRaw;
  for (char &c : domainLower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return utf8ToJstring(env, offlineResultJson(domainLower == "text", bid, outId, count, segments));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_engine_SegmentationEngineNative_nativeFlush(JNIEnv *env, jclass,
                                                                       jstring engineId) {
  std::string error;
  seg_engine_flush(sherpaonnx::JStringToUtf8(env, engineId), &error);
  return utf8ToJstring(env, "{\"ok\":true}");
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_segment_engine_SegmentationEngineNative_nativePeekAnnotation(JNIEnv *env,
                                                                                jclass,
                                                                                jstring segmentId) {
  std::string reason;
  std::string source;
  int64_t createdAtMs = 0;
  int segmentIndex = 0;
  if (!seg_engine_peek_annotation(sherpaonnx::JStringToUtf8(env, segmentId), &reason, &source, &createdAtMs,
                                  &segmentIndex)) {
    return utf8ToJstring(env, "{\"found\":false}");
  }
  std::string j = "{\"found\":true,\"reason\":\"" + so::SoJsonEscape(reason) + "\"";
  j += ",\"source\":\"" + so::SoJsonEscape(source) + "\"";
  j += ",\"createdAtMs\":" + std::to_string(createdAtMs);
  j += ",\"segmentIndex\":" + std::to_string(segmentIndex);
  j += "}";
  return utf8ToJstring(env, j);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_segment_engine_SegmentationEngineNative_nativeRecordAnnotation(
    JNIEnv *env, jclass, jstring segmentId, jstring reason, jstring source, jlong createdAtMs,
    jint segmentIndex) {
  seg_engine_record_annotation(sherpaonnx::JStringToUtf8(env, segmentId), sherpaonnx::JStringToUtf8(env, reason),
                               sherpaonnx::JStringToUtf8(env, source), static_cast<int64_t>(createdAtMs),
                               static_cast<int>(segmentIndex));
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_segment_engine_SegmentationEngineNative_nativeReleaseAll(JNIEnv *, jclass) {
  seg_engine_release_all();
}

}  // extern "C"
