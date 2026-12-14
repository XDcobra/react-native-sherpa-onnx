/**
 * sherpa-onnx-stt-wrapper.cpp
 *
 * Purpose: Converts C++ SttDetectResult to a Java HashMap for nativeDetectSttModel. Contains
 * STT model kind string mapping and path marshalling. Used by sherpa-onnx-module-jni.cpp.
 */
#include "sherpa-onnx-stt-wrapper.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"

namespace sherpaonnx {

namespace {

const char* SttModelKindToString(SttModelKind k) {
  switch (k) {
    case SttModelKind::kTransducer: return "transducer";
    case SttModelKind::kNemoTransducer: return "nemo_transducer";
    case SttModelKind::kParaformer: return "paraformer";
    case SttModelKind::kNemoCtc: return "nemo_ctc";
    case SttModelKind::kWenetCtc: return "wenet_ctc";
    case SttModelKind::kSenseVoice: return "sense_voice";
    case SttModelKind::kZipformerCtc: return "zipformer_ctc";
    case SttModelKind::kWhisper: return "whisper";
    case SttModelKind::kFunAsrNano: return "funasr_nano";
    case SttModelKind::kQwen3Asr: return "qwen3_asr";
    case SttModelKind::kCohereTranscribe: return "cohere_transcribe";
    case SttModelKind::kFireRedAsr: return "fire_red_asr";
    case SttModelKind::kMoonshine: return "moonshine";
    case SttModelKind::kMoonshineV2: return "moonshine_v2";
    case SttModelKind::kDolphin: return "dolphin";
    case SttModelKind::kCanary: return "canary";
    case SttModelKind::kOmnilingual: return "omnilingual";
    case SttModelKind::kMedAsr: return "medasr";
    case SttModelKind::kTeleSpeechCtc: return "telespeech_ctc";
    case SttModelKind::kToneCtc: return "tone_ctc";
    default: return "unknown";
  }
}

}  // namespace

jobject SttDetectResultToJava(JNIEnv* env, const SttDetectResult& result) {
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!mapClass) return nullptr;
  jmethodID mapInit = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID mapPut = env->GetMethodID(mapClass, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
  if (!mapInit || !mapPut) {
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }
  jobject map = env->NewObject(mapClass, mapInit);
  env->DeleteLocalRef(mapClass);
  if (!map) return nullptr;

  PutBoolean(env, map, mapPut, "success", result.ok);
  PutBoolean(env, map, mapPut, "isStreaming", result.isStreaming);
  PutString(env, map, mapPut, "error", result.error);
  PutBoolean(env, map, mapPut, "isHardwareSpecificUnsupported", result.isHardwareSpecificUnsupported);
  PutString(env, map, mapPut, "modelType", SttModelKindToString(result.selectedKind));

  jobject detectedList = BuildDetectedModelsList(env, result.detectedModels);
  if (detectedList) {
    jstring keyDetected = env->NewStringUTF("detectedModels");
    env->CallObjectMethod(map, mapPut, keyDetected, detectedList);
    env->DeleteLocalRef(keyDetected);
    env->DeleteLocalRef(detectedList);
  }

  std::vector<std::string> detectionSourceStrings;
  detectionSourceStrings.reserve(result.detectionSources.size());
  for (DetectionSource s : result.detectionSources) {
    detectionSourceStrings.emplace_back(DetectionSourceToLiteral(s));
  }
  jobject detectionSourcesList = BuildStringList(env, detectionSourceStrings);
  if (detectionSourcesList) {
    jstring keyDetectionSources = env->NewStringUTF("detectionSources");
    env->CallObjectMethod(map, mapPut, keyDetectionSources, detectionSourcesList);
    env->DeleteLocalRef(keyDetectionSources);
    env->DeleteLocalRef(detectionSourcesList);
  }

  jobject derivedLangsList = BuildPublicLanguageRowList(env, result.derivedLanguages);
  if (derivedLangsList) {
    jstring keyLangs = env->NewStringUTF("languages");
    env->CallObjectMethod(map, mapPut, keyLangs, derivedLangsList);
    env->DeleteLocalRef(keyLangs);
    env->DeleteLocalRef(derivedLangsList);
  }
  PutString(env, map, mapPut, "quantization", result.quantization);

  // The one key list of the paths (SttModelPathsToStringMap, which the custom init reads back
  // with FillSttModelPathsFromStringMap): the QNN context binaries included.
  jobject pathsMap = BuildStringStringMap(env, SttModelPathsToStringMap(result.paths));
  if (pathsMap) {
    jstring keyPaths = env->NewStringUTF("paths");
    env->CallObjectMethod(map, mapPut, keyPaths, pathsMap);
    env->DeleteLocalRef(keyPaths);
    env->DeleteLocalRef(pathsMap);
  }
  return map;
}

}  // namespace sherpaonnx
