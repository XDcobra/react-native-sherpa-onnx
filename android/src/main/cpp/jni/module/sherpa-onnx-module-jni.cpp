/**
 * sherpa-onnx-module-jni.cpp
 *
 * Purpose: JNI entry points for SherpaOnnxModule: nativeTestSherpaInit, nativeProbeProvider,
 * nativeDetectSttModel, nativeDetectTtsModel.
 * Used by Kotlin to probe
 * capabilities and get model paths for the Kotlin STT/TTS API.
 */
#include <jni.h>
#include <string>
#include <optional>

#include "jni/jni_utf8.h"
#include "ort/ProviderProbe.h"
#include "ort/QnnRuntime.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-stt-wrapper.h"
#include "sherpa-onnx-tts-wrapper.h"
#include "sherpa-onnx-enhancement-detect-wrapper.h"
#include "sherpa-onnx-separation-detect-wrapper.h"
#include "sherpa-onnx-speaker-embedding-detect-wrapper.h"
#include "sherpa-onnx-diarization-detect-wrapper.h"
#include "sherpa-onnx-punctuation-wrapper.h"
#include "sherpa-onnx-vad-wrapper.h"
#include "sherpa-onnx-alignment-wrapper.h"
#include "sherpa-onnx-slid-detect-wrapper.h"
#include "sherpa-onnx-kws-detect-wrapper.h"
#include "sherpa-onnx-audio-tagging-detect-wrapper.h"
#include "sherpa-onnx-model-detect-unified.h"
#include "sherpa-onnx-unified-detect-wrapper.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-validate-custom.h"
#include "../diagnostic/NativeDiagnostic.h"
#include "ort/NativeRunGuard.h"

namespace {

std::optional<std::string> OptionalJstring(JNIEnv* env, jstring value) {
  if (!value) return std::nullopt;
  const char* c = env->GetStringUTFChars(value, nullptr);
  if (!c) {
    return std::nullopt;
  }
  if (c[0] == '\0') {
    env->ReleaseStringUTFChars(value, c);
    return std::nullopt;
  }
  std::string out(c);
  env->ReleaseStringUTFChars(value, c);
  return out;
}

bool CopyOptionalJstring(
    JNIEnv* env,
    jstring value,
    std::optional<std::string>& out) {
  if (!value) {
    return true;
  }
  const char* c = env->GetStringUTFChars(value, nullptr);
  if (!c) {
    return false;
  }
  if (c[0] != '\0') {
    out = std::string(c);
  }
  env->ReleaseStringUTFChars(value, c);
  return true;
}

bool CopyModelTypeJstring(JNIEnv* env, jstring value, std::string& out) {
  if (!value) {
    out = "auto";
    return true;
  }
  const char* c = env->GetStringUTFChars(value, nullptr);
  if (!c) {
    return false;
  }
  out = c;
  env->ReleaseStringUTFChars(value, c);
  return true;
}

bool CopyRequiredJstring(JNIEnv* env, jstring value, std::string& out) {
  if (!value) {
    out.clear();
    return true;
  }
  const char* c = env->GetStringUTFChars(value, nullptr);
  if (!c) {
    return false;
  }
  out = c;
  env->ReleaseStringUTFChars(value, c);
  return true;
}

std::optional<std::string> HashMapGetString(
    JNIEnv* env,
    jobject map,
    jmethodID get,
    const char* key) {
  jstring jkey = env->NewStringUTF(key);
  if (!jkey) return std::nullopt;
  jobject jval = env->CallObjectMethod(map, get, jkey);
  env->DeleteLocalRef(jkey);
  if (!jval) return std::nullopt;
  auto str = OptionalJstring(env, static_cast<jstring>(jval));
  env->DeleteLocalRef(jval);
  return str;
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeTestSherpaInit(JNIEnv* env, jobject /* this */) {
  SHERPA_DIAG("module.init", "libs_loaded");
  return env->NewStringUTF("sherpa-onnx native (libsherpaonnx) loaded");
}

// The provider a `<MODULE>_PROVIDER_FAILED` text names, "unknown" when it names none: the one
// reader (ort/NativeRunGuard.h ProviderFailureProvider) behind every Kotlin provider rejection
// and the pipeline completion's `errorProvider`.
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_errors_ProviderFailureNative_nativeProviderOf(
    JNIEnv* env,
    jclass /* clazz */,
    jstring j_message) {
  return sherpaonnx::NewJStringUtf8(
      env, sherpaonnx::ProviderFailureProvider(sherpaonnx::JStringToUtf8(env, j_message)));
}

// The shared execution-provider probe (ort/ProviderProbe.h): one call for XNNPACK, NNAPI and QNN.
// `provider` is the entry to probe (`<name>` or `<name>:<file>`), `model` the bytes of the model
// whose session is probed (null: the built-in model), `sdkInt` the device's API level.
// Returns the result as JSON ({"providerCompiled","hasAccelerator","canInit","reason"?,"message"?}).
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeProbeProvider(
    JNIEnv* env,
    jobject /* this */,
    jstring j_provider,
    jbyteArray j_model,
    jint sdk_int) {
  sherpa_onnx::ProviderProbeRequest request;
  if (auto provider = OptionalJstring(env, j_provider)) request.provider = *provider;
  request.android_api = static_cast<int>(sdk_int);
  // The model is read in place: ART hands out the elements of a large array (a model is one)
  // without a copy, so the native side holds no second copy of the bytes. JNI_ABORT releases
  // without writing back. The array stays referenced by Kotlin for the whole call.
  jbyte* model_bytes = nullptr;
  if (j_model != nullptr) {
    const jsize len = env->GetArrayLength(j_model);
    if (len > 0) {
      model_bytes = env->GetByteArrayElements(j_model, nullptr);
      if (model_bytes != nullptr) {
        request.model_view = reinterpret_cast<const uint8_t*>(model_bytes);
        request.model_view_size = static_cast<size_t>(len);
      }
    }
  }
  const std::string json = sherpa_onnx::ProbeProvider(request).ToJson();
  if (model_bytes != nullptr) env->ReleaseByteArrayElements(j_model, model_bytes, JNI_ABORT);
  // The JSON can carry a caller's path (4-byte characters): NewStringUTF needs Modified UTF-8.
  return sherpaonnx::NewJStringUtf8(env, json);
}

// The QNN runtime (ort/QnnRuntime.h). Both return JSON; neither throws or exits.
// Probe: {"ok","reason","message"?,"buildId"?,"simulated"}.
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeProbeQnnRuntime(JNIEnv* env, jobject /* this */) {
  return sherpaonnx::NewJStringUtf8(env, sherpa_onnx::ProbeQnnRuntime().ToJson());
}

// Prepare: sets ADSP_LIBRARY_PATH (skelDir and the app's native library dir first) and loads the
// QNN libraries for the rest of the process.
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativePrepareQnnRuntime(
    JNIEnv* env, jobject /* this */, jstring j_skel_dir, jstring j_native_library_dir) {
  sherpa_onnx::QnnPrepareOptions options;
  if (auto v = OptionalJstring(env, j_skel_dir)) options.skel_dir = *v;
  if (auto v = OptionalJstring(env, j_native_library_dir)) options.native_library_dir = *v;
  return sherpaonnx::NewJStringUtf8(env, sherpa_onnx::PrepareQnnRuntime(options).ToJson());
}

// Debug-only QNN simulation of the device facts and of the two calls above ("" clears):
// "ok", "unavailable" (not compiled into this build, release builds) or "error:<message>".
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeSetQnnSimulation(JNIEnv* env, jobject /* this */, jstring j_spec) {
  const std::string spec = OptionalJstring(env, j_spec).value_or("");
  std::string error;
  const bool ok = sherpa_onnx::SetQnnSimulation(spec, &error);
  return sherpaonnx::NewJStringUtf8(env, ok ? std::string("ok") : error.empty() ? std::string("unavailable")
                                                                            : "error:" + error);
}

// The simulation in effect ("" when off).
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeQnnSimulationSpec(JNIEnv* env, jobject /* this */) {
  return sherpaonnx::NewJStringUtf8(env, sherpa_onnx::QnnSimulationSpec());
}

// The device facts of the QNN check (HostFacts: ro.soc.*, the SoC table), as JSON.
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeQnnDeviceFacts(JNIEnv* env, jobject /* this */) {
  return sherpaonnx::NewJStringUtf8(env, sherpa_onnx::QnnDeviceFactsJson());
}

// The execution providers of this ONNX Runtime binary, lower case (ort/ProviderProbe.h).
JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeAvailableProviders(
    JNIEnv* env,
    jobject /* this */) {
  const std::vector<std::string> names = sherpa_onnx::AvailableProviderNames();
  jclass string_class = env->FindClass("java/lang/String");
  if (string_class == nullptr) return nullptr;
  jobjectArray out = env->NewObjectArray(static_cast<jsize>(names.size()), string_class, nullptr);
  env->DeleteLocalRef(string_class);
  if (out == nullptr) return nullptr;
  for (size_t i = 0; i < names.size(); ++i) {
    jstring s = sherpaonnx::NewJStringUtf8(env, names[i]);
    env->SetObjectArrayElement(out, static_cast<jsize>(i), s);
    if (s != nullptr) env->DeleteLocalRef(s);
  }
  return out;
}

// Detect STT model from optional directory and/or asset name. Returns HashMap with unified detect fields.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectSttModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization,
    jboolean j_debug) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }

  SHERPA_DIAG("stt.detect", "start");
  sherpaonnx::SttDetectResult result = sherpaonnx::DetectSttModel(
      model_dir,
      asset_name,
      model_type,
      quantization,
      (j_debug == JNI_TRUE));
  SHERPA_DIAG("stt.detect", "end");
  return sherpaonnx::SttDetectResultToJava(env, result);
}

// Detect TTS model: optional directory path and/or asset name (release id stem). Returns HashMap.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectTtsModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }

  sherpaonnx::TtsDetectResult result = sherpaonnx::DetectTtsModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::TtsDetectResultToJava(env, result);
}

// Detect enhancement model from optional directory and/or asset name. Returns HashMap with unified detect fields.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectEnhancementModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }

  sherpaonnx::EnhancementDetectResult result =
      sherpaonnx::DetectEnhancementModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::EnhancementDetectResultToJava(env, result);
}

// Source separation: Spleeter (vocals+accompaniment) or UVR (single ONNX). Offline only.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectSeparationModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }

  sherpaonnx::SeparationDetectResult result =
      sherpaonnx::DetectSeparationModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SeparationDetectResultToJava(env, result);
}

// Speaker embedding: wespeaker / 3d-speaker / nemo (offline only).
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectSpeakerEmbeddingModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }

  sherpaonnx::SpeakerEmbeddingDetectResult result =
      sherpaonnx::DetectSpeakerEmbeddingModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SpeakerEmbeddingDetectResultToJava(env, result);
}

// Speaker diarization segmentation: pyannote / reverb (offline only).
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectDiarizationModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }

  sherpaonnx::DiarizationDetectResult result =
      sherpaonnx::DetectDiarizationModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::DiarizationDetectResultToJava(env, result);
}

// Punctuation: CT-transformer (offline) or CNN-BiLSTM (online) layout. Returns HashMap with detect fields.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectPunctuationModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }

  sherpaonnx::PunctuationDetectResult result =
      sherpaonnx::DetectPunctuationModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::PunctuationDetectResultToJava(env, result);
}

// Detect VAD model from optional directory and/or asset name. Returns HashMap with unified detect fields.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectVadModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }

  sherpaonnx::VadDetectResult result =
      sherpaonnx::DetectVadModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::VadDetectResultToJava(env, result);
}

// Detect alignment model in directory. Returns HashMap with success, error, detectedModels, modelType, paths.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectAlignmentModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_model_type,
    jstring j_quantization) {
  std::string model_dir;
  std::string model_type;
  if (!CopyRequiredJstring(env, j_model_dir, model_dir) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }

  sherpaonnx::AlignmentDetectResult result =
      sherpaonnx::DetectAlignmentModel(model_dir, model_type, quantization);
  return sherpaonnx::AlignmentDetectResultToJava(env, result);
}

// Language ID: Whisper multilingual model detection. Returns HashMap with detect fields.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectLanguageIdModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }

  sherpaonnx::LanguageIdDetectResult result =
      sherpaonnx::DetectLanguageIdModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::LanguageIdDetectResultToJava(env, result);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectKwsModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }
  const auto result =
      sherpaonnx::DetectKwsModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::KwsDetectResultToJava(env, result);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectAudioTaggingModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) {
  std::optional<std::string> model_dir;
  std::optional<std::string> asset_name;
  std::string model_type;
  if (!CopyOptionalJstring(env, j_model_dir, model_dir) ||
      !CopyOptionalJstring(env, j_asset_name, asset_name) ||
      !CopyModelTypeJstring(env, j_model_type, model_type)) {
    return nullptr;
  }
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }
  const auto result = sherpaonnx::DetectAudioTaggingModel(
      model_dir, asset_name, model_type, quantization);
  return sherpaonnx::AudioTaggingDetectResultToJava(env, result);
}

}  // extern "C"

extern "C" {

// Unified model detection (TTS→STT→VAD→Punctuation→Enhancement→Separation→Alignment). Returns HashMap.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_quantization) {
  auto model_dir = OptionalJstring(env, j_model_dir);
  auto asset_name = OptionalJstring(env, j_asset_name);
  std::string quantization;
  if (auto q = OptionalJstring(env, j_quantization)) {
    quantization = *q;
  }
  sherpaonnx::UnifiedModelDetectResult result =
      sherpaonnx::DetectModel(model_dir, asset_name, quantization);
  return sherpaonnx::UnifiedDetectResultToJava(env, result);
}

// Batch unified detection. Input: ArrayList<HashMap> with modelDir/assetName keys.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectModelsBatch(
    JNIEnv* env,
    jobject /* this */,
    jobject j_inputs) {
  if (!j_inputs) {
    jclass listClass = env->FindClass("java/util/ArrayList");
    if (!listClass) return nullptr;
    jmethodID listInit = env->GetMethodID(listClass, "<init>", "()V");
    jobject empty = listInit ? env->NewObject(listClass, listInit) : nullptr;
    env->DeleteLocalRef(listClass);
    return empty;
  }

  jclass listClass = env->FindClass("java/util/ArrayList");
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!listClass || !mapClass) return nullptr;
  jmethodID listSize = env->GetMethodID(listClass, "size", "()I");
  jmethodID listGet = env->GetMethodID(listClass, "get", "(I)Ljava/lang/Object;");
  jmethodID listInit = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID listAdd = env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  jmethodID mapGet = env->GetMethodID(
      mapClass,
      "get",
      "(Ljava/lang/Object;)Ljava/lang/Object;");
  if (!listSize || !listGet || !listInit || !listAdd || !mapGet) {
    env->DeleteLocalRef(listClass);
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }

  const jint count = env->CallIntMethod(j_inputs, listSize);
  std::vector<sherpaonnx::UnifiedModelDetectInput> inputs;
  inputs.reserve(static_cast<size_t>(count > 0 ? count : 0));
  for (jint i = 0; i < count; ++i) {
    jobject entry = env->CallObjectMethod(j_inputs, listGet, i);
    if (!entry) continue;
    sherpaonnx::UnifiedModelDetectInput input;
    input.model_dir = HashMapGetString(env, entry, mapGet, "modelDir");
    input.asset_name = HashMapGetString(env, entry, mapGet, "assetName");
    if (auto q = HashMapGetString(env, entry, mapGet, "quantization")) {
      input.quantization = *q;
    }
    inputs.push_back(std::move(input));
    env->DeleteLocalRef(entry);
  }

  std::vector<sherpaonnx::UnifiedModelDetectResult> results =
      sherpaonnx::DetectModelsBatch(inputs);

  jobject outList = env->NewObject(listClass, listInit);
  env->DeleteLocalRef(listClass);
  env->DeleteLocalRef(mapClass);
  if (!outList) return nullptr;

  for (const auto& result : results) {
    jobject map = sherpaonnx::UnifiedDetectResultToJava(env, result);
    if (map) {
      env->CallBooleanMethod(outList, listAdd, map);
      env->DeleteLocalRef(map);
    }
  }
  return outList;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeValidateCustomModelPaths(
    JNIEnv* env,
    jobject /* this */,
    jstring j_category,
    jstring j_model_type,
    jobject j_paths) {
  auto category = OptionalJstring(env, j_category);
  auto modelType = OptionalJstring(env, j_model_type);
  if (!category || !modelType) {
    sherpaonnx::CustomModelValidationResult invalid;
    invalid.ok = false;
    invalid.error = "category and modelType are required";
    return sherpaonnx::BuildCustomValidationResultMap(env, invalid);
  }

  const auto paths = sherpaonnx::JavaHashMapToStringMap(env, j_paths);
  const auto result = sherpaonnx::ValidateCustomModelPaths(
      *category,
      *modelType,
      paths,
      "custom");
  return sherpaonnx::BuildCustomValidationResultMap(env, result);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeGetCustomModelPathRequirements(
    JNIEnv* env,
    jobject /* this */,
    jstring j_category,
    jstring j_model_type) {
  auto category = OptionalJstring(env, j_category);
  auto modelType = OptionalJstring(env, j_model_type);
  if (!category || !modelType) {
    return sherpaonnx::BuildCustomPathRequirementsMap(env, {});
  }

  const auto requirements = sherpaonnx::GetCustomModelPathRequirements(
      *category,
      *modelType);
  return sherpaonnx::BuildCustomPathRequirementsMap(env, requirements);
}

}  // extern "C"
