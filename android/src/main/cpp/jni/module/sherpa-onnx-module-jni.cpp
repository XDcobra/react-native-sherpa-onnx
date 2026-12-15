/**
 * sherpa-onnx-module-jni.cpp
 *
 * Purpose: JNI entry points for SherpaOnnxModule: nativeTestSherpaInit, nativeProbeProvider,
 * nativeDetectSttModel, nativeDetectTtsModel.
 * Used by Kotlin to probe
 * capabilities and get model paths for the Kotlin STT/TTS API.
 */
#include "common/DetectResultValue.h"
#include "jni/jni_so_value.h"
#include <jni.h>
#include <string>
#include <optional>

#include "jni/jni_native_guard.h"
#include "jni/jni_utf8.h"
#include "ort/ProviderProbe.h"
#include "ort/QnnRuntime.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-unified.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-validate-custom.h"
#include "../diagnostic/NativeDiagnostic.h"
#include "ort/NativeRunGuard.h"

namespace {

std::optional<std::string> HashMapGetString(
    JNIEnv* env,
    jobject map,
    jmethodID get,
    const char* key) {
  jstring jkey = env->NewStringUTF(key);
  if (env->ExceptionCheck() || !jkey) {
    if (jkey) env->DeleteLocalRef(jkey);
    return std::nullopt;
  }
  jobject jval = env->CallObjectMethod(map, get, jkey);
  env->DeleteLocalRef(jkey);
  if (env->ExceptionCheck() || !jval) {
    if (jval) env->DeleteLocalRef(jval);
    return std::nullopt;
  }
  std::string s = sherpaonnx::JStringToUtf8(env, static_cast<jstring>(jval));
  env->DeleteLocalRef(jval);
  if (s.empty()) return std::nullopt;
  return s;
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
  if (auto provider = sherpaonnx::OptionalJStringToUtf8(env, j_provider)) request.provider = *provider;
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
  jstring result = nullptr;
  sherpaonnx::JniGuardNativeRun(env, "probeQnnRuntime", [&] {
    result = sherpaonnx::NewJStringUtf8(env, sherpa_onnx::ProbeQnnRuntime().ToJson());
  });
  return result;
}

// Prepare: sets ADSP_LIBRARY_PATH (skelDir and the app's native library dir first) and loads the
// QNN libraries for the rest of the process.
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativePrepareQnnRuntime(
    JNIEnv* env, jobject /* this */, jstring j_skel_dir, jstring j_lib_dir, jstring j_native_library_dir) {
  jstring result = nullptr;
  sherpaonnx::JniGuardNativeRun(env, "prepareQnnRuntime", [&] {
    sherpa_onnx::QnnPrepareOptions options;
    options.lib_dir = sherpaonnx::JStringToUtf8(env, j_lib_dir);
    if (env->ExceptionCheck()) return;
    options.skel_dir = sherpaonnx::JStringToUtf8(env, j_skel_dir);
    if (env->ExceptionCheck()) return;
    options.native_library_dir = sherpaonnx::JStringToUtf8(env, j_native_library_dir);
    if (env->ExceptionCheck()) return;
    result = sherpaonnx::NewJStringUtf8(env, sherpa_onnx::PrepareQnnRuntime(options).ToJson());
  });
  return result;
}

// Debug-only QNN simulation of the device facts and of the two calls above ("" clears):
// "ok", "unavailable" (not compiled into this build, release builds) or "error:<message>".
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeSetQnnSimulation(JNIEnv* env, jobject /* this */, jstring j_spec) {
  const std::string spec = sherpaonnx::JStringToUtf8(env, j_spec);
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
    jboolean j_debug) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;

  SHERPA_DIAG("stt.detect", "start");
  sherpaonnx::SttDetectResult result = sherpaonnx::DetectSttModel(
      model_dir,
      asset_name,
      model_type,
      quantization,
      (j_debug == JNI_TRUE));
  SHERPA_DIAG("stt.detect", "end");
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

// Detect TTS model: optional directory path and/or asset name (release id stem). Returns HashMap.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectTtsModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;

  sherpaonnx::TtsDetectResult result = sherpaonnx::DetectTtsModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

// Detect enhancement model from optional directory and/or asset name. Returns HashMap with unified detect fields.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectEnhancementModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;

  sherpaonnx::EnhancementDetectResult result =
      sherpaonnx::DetectEnhancementModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

// Source separation: Spleeter (vocals+accompaniment) or UVR (single ONNX). Offline only.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectSeparationModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;

  sherpaonnx::SeparationDetectResult result =
      sherpaonnx::DetectSeparationModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

// Speaker embedding: wespeaker / 3d-speaker / nemo (offline only).
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectSpeakerEmbeddingModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;

  sherpaonnx::SpeakerEmbeddingDetectResult result =
      sherpaonnx::DetectSpeakerEmbeddingModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

// Speaker diarization segmentation: pyannote / reverb (offline only).
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectDiarizationModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;

  sherpaonnx::DiarizationDetectResult result =
      sherpaonnx::DetectDiarizationModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

// Punctuation: CT-transformer (offline) or CNN-BiLSTM (online) layout. Returns HashMap with detect fields.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectPunctuationModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;

  sherpaonnx::PunctuationDetectResult result =
      sherpaonnx::DetectPunctuationModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

// Detect VAD model from optional directory and/or asset name. Returns HashMap with unified detect fields.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectVadModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;

  sherpaonnx::VadDetectResult result =
      sherpaonnx::DetectVadModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

// Detect alignment model in directory. Returns HashMap with success, error, detectedModels, modelType, paths.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectAlignmentModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_model_type,
    jstring j_quantization) try {
  std::string model_dir = sherpaonnx::JStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;

  sherpaonnx::AlignmentDetectResult result =
      sherpaonnx::DetectAlignmentModel(model_dir, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

// Language ID: Whisper multilingual model detection. Returns HashMap with detect fields.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectLanguageIdModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;

  sherpaonnx::LanguageIdDetectResult result =
      sherpaonnx::DetectLanguageIdModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectKwsModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;
  const auto result =
      sherpaonnx::DetectKwsModel(model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectAudioTaggingModel(
    JNIEnv* env,
    jobject /* this */,
    jstring j_model_dir,
    jstring j_asset_name,
    jstring j_model_type,
    jstring j_quantization) try {
  std::optional<std::string> model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  std::optional<std::string> asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  std::string model_type =
      j_model_type ? sherpaonnx::JStringToUtf8(env, j_model_type) : "auto";
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;
  const auto result = sherpaonnx::DetectAudioTaggingModel(
      model_dir, asset_name, model_type, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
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
    jstring j_quantization) try {
  auto model_dir = sherpaonnx::OptionalJStringToUtf8(env, j_model_dir);
  if (env->ExceptionCheck()) return nullptr;
  auto asset_name = sherpaonnx::OptionalJStringToUtf8(env, j_asset_name);
  if (env->ExceptionCheck()) return nullptr;
  const auto quantization = sherpaonnx::JStringToUtf8(env, j_quantization);
  if (env->ExceptionCheck()) return nullptr;
  sherpaonnx::UnifiedModelDetectResult result =
      sherpaonnx::DetectModel(model_dir, asset_name, quantization);
  return sherpaonnx::SoValueToJObject(env, sherpaonnx::BuildDetectResultValue(result));
} catch (...) {
  return nullptr;
}

// Batch unified detection. Input: ArrayList<HashMap> with modelDir/assetName keys.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeDetectModelsBatch(
    JNIEnv* env,
    jobject /* this */,
    jobject j_inputs) try {
  if (!j_inputs) return sherpaonnx::SoValueToJObject(env, so::Value::MakeArray());

  jclass listClass = env->FindClass("java/util/ArrayList");
  if (!listClass) return nullptr;
  jmethodID listSize = env->GetMethodID(listClass, "size", "()I");
  jmethodID listGet = listSize ? env->GetMethodID(listClass, "get", "(I)Ljava/lang/Object;") : nullptr;
  env->DeleteLocalRef(listClass);
  if (!listGet) return nullptr;
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!mapClass) return nullptr;
  jmethodID mapGet = env->GetMethodID(mapClass, "get", "(Ljava/lang/Object;)Ljava/lang/Object;");
  env->DeleteLocalRef(mapClass);
  if (!mapGet) return nullptr;

  const jint count = env->CallIntMethod(j_inputs, listSize);
  if (env->ExceptionCheck()) return nullptr;
  std::vector<sherpaonnx::UnifiedModelDetectInput> inputs;
  inputs.reserve(static_cast<size_t>(count > 0 ? count : 0));
  for (jint i = 0; i < count; ++i) {
    jobject entry = env->CallObjectMethod(j_inputs, listGet, i);
    if (env->ExceptionCheck()) {
      if (entry) env->DeleteLocalRef(entry);
      return nullptr;
    }
    if (!entry) continue;
    sherpaonnx::UnifiedModelDetectInput input;
    input.model_dir = HashMapGetString(env, entry, mapGet, "modelDir");
    if (!env->ExceptionCheck()) input.asset_name = HashMapGetString(env, entry, mapGet, "assetName");
    if (!env->ExceptionCheck()) {
      if (auto q = HashMapGetString(env, entry, mapGet, "quantization")) input.quantization = *q;
    }
    env->DeleteLocalRef(entry);
    if (env->ExceptionCheck()) return nullptr;
    inputs.push_back(std::move(input));
  }

  auto out = so::Value::MakeArray();
  out.Reserve(inputs.size());
  for (const auto& result : sherpaonnx::DetectModelsBatch(inputs)) {
    out.Push(sherpaonnx::BuildDetectResultValue(result));
  }
  return sherpaonnx::SoValueToJObject(env, out);
} catch (...) {
  return nullptr;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeValidateCustomModelPaths(
    JNIEnv* env,
    jobject /* this */,
    jstring j_category,
    jstring j_model_type,
    jobject j_paths) {
  auto category = sherpaonnx::OptionalJStringToUtf8(env, j_category);
  if (env->ExceptionCheck()) return nullptr;
  auto modelType = sherpaonnx::OptionalJStringToUtf8(env, j_model_type);
  if (env->ExceptionCheck()) return nullptr;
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
  auto category = sherpaonnx::OptionalJStringToUtf8(env, j_category);
  if (env->ExceptionCheck()) return nullptr;
  auto modelType = sherpaonnx::OptionalJStringToUtf8(env, j_model_type);
  if (env->ExceptionCheck()) return nullptr;
  if (!category || !modelType) {
    return sherpaonnx::BuildCustomPathRequirementsMap(env, {});
  }

  const auto requirements = sherpaonnx::GetCustomModelPathRequirements(
      *category,
      *modelType);
  return sherpaonnx::BuildCustomPathRequirementsMap(env, requirements);
}

}  // extern "C"
