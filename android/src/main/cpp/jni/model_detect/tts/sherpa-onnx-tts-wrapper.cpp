/**
 * sherpa-onnx-tts-wrapper.cpp
 *
 * Purpose: Converts C++ TtsDetectResult to a Java HashMap for nativeDetectTtsModel. Contains
 * TTS model kind string mapping and path marshalling. Used by sherpa-onnx-module-jni.cpp.
 */
#include "sherpa-onnx-tts-wrapper.h"
#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"

namespace sherpaonnx {

namespace {

const char* TtsModelKindToString(TtsModelKind k) {
  switch (k) {
    case TtsModelKind::kVits: return "vits";
    case TtsModelKind::kMatcha: return "matcha";
    case TtsModelKind::kKokoro: return "kokoro";
    case TtsModelKind::kKitten: return "kitten";
    case TtsModelKind::kPocket: return "pocket";
    case TtsModelKind::kZipvoice: return "zipvoice";
    case TtsModelKind::kSupertonic: return "supertonic";
    default: return "unknown";
  }
}

}  // namespace

jobject TtsDetectResultToJava(JNIEnv* env, const TtsDetectResult& result) {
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
  PutString(env, map, mapPut, "error", result.error);
  PutString(env, map, mapPut, "modelType", TtsModelKindToString(result.selectedKind));

  jobject detectedList = BuildDetectedModelsList(env, result.detectedModels);
  if (detectedList) {
    jstring keyDetected = env->NewStringUTF("detectedModels");
    env->CallObjectMethod(map, mapPut, keyDetected, detectedList);
    env->DeleteLocalRef(keyDetected);
    env->DeleteLocalRef(detectedList);
  }

  jobject lexiconLanguagesList = BuildLexiconLanguagesList(env, result.lexiconLanguages);
  if (lexiconLanguagesList) {
    jstring keyLexiconLanguages = env->NewStringUTF("lexiconLanguages");
    env->CallObjectMethod(map, mapPut, keyLexiconLanguages, lexiconLanguagesList);
    env->DeleteLocalRef(keyLexiconLanguages);
    env->DeleteLocalRef(lexiconLanguagesList);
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

  jobject derivedLangs = BuildPublicLanguageRowList(env, result.derivedLanguages);
  if (derivedLangs) {
    jstring keyLang = env->NewStringUTF("languages");
    env->CallObjectMethod(map, mapPut, keyLang, derivedLangs);
    env->DeleteLocalRef(keyLang);
    env->DeleteLocalRef(derivedLangs);
  }
  PutString(env, map, mapPut, "quantization", result.quantization);
  PutString(env, map, mapPut, "sizeTier", result.sizeTier);
  if (result.numSpeakers >= 0) {
    jclass integerClass = env->FindClass("java/lang/Integer");
    jmethodID valueOf = integerClass
        ? env->GetStaticMethodID(integerClass, "valueOf", "(I)Ljava/lang/Integer;")
        : nullptr;
    if (valueOf) {
      jobject boxed = env->CallStaticObjectMethod(integerClass, valueOf,
                                                  static_cast<jint>(result.numSpeakers));
      jstring keyNumSpeakers = env->NewStringUTF("numSpeakers");
      env->CallObjectMethod(map, mapPut, keyNumSpeakers, boxed);
      env->DeleteLocalRef(keyNumSpeakers);
      if (boxed) env->DeleteLocalRef(boxed);
    }
    if (integerClass) env->DeleteLocalRef(integerClass);
    if (env->ExceptionCheck()) env->ExceptionClear();
  }

  PutPathsMap(env, map, mapPut, TtsModelPathsToStringMap(result.paths));
  return map;
}

}  // namespace sherpaonnx
