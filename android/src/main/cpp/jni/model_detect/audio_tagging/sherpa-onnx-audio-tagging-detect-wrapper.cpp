#include "sherpa-onnx-audio-tagging-detect-wrapper.h"

#include "sherpa-onnx-detect-jni-common.h"
#include "sherpa-onnx-model-path-fill.h"

namespace sherpaonnx {
namespace {

const char* AudioTaggingModelKindToJava(AudioTaggingModelKind kind) {
  switch (kind) {
    case AudioTaggingModelKind::kCed:
      return "ced";
    case AudioTaggingModelKind::kZipformer:
      return "zipformer";
    default:
      return "unknown";
  }
}

}  // namespace

jobject AudioTaggingDetectResultToJava(
    JNIEnv* env,
    const AudioTaggingDetectResult& result) {
  jclass mapClass = env->FindClass("java/util/HashMap");
  if (!mapClass) return nullptr;
  jmethodID mapInit = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID mapPut = env->GetMethodID(
      mapClass, "put",
      "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
  if (!mapInit || !mapPut) {
    env->DeleteLocalRef(mapClass);
    return nullptr;
  }
  jobject map = env->NewObject(mapClass, mapInit);
  env->DeleteLocalRef(mapClass);
  if (!map) return nullptr;

  PutBoolean(env, map, mapPut, "success", result.ok);
  PutBoolean(env, map, mapPut, "isStreaming", false);
  PutString(env, map, mapPut, "error", result.error);
  PutString(env, map, mapPut, "modelType", AudioTaggingModelKindToJava(result.selectedKind));

  jobject detected = BuildDetectedModelsList(env, result.detectedModels);
  if (detected) {
    jstring key = env->NewStringUTF("detectedModels");
    env->CallObjectMethod(map, mapPut, key, detected);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(detected);
  }

  std::vector<std::string> sourceStrings;
  for (DetectionSource source : result.detectionSources) {
    sourceStrings.emplace_back(DetectionSourceToLiteral(source));
  }
  jobject sources = BuildStringList(env, sourceStrings);
  if (sources) {
    jstring key = env->NewStringUTF("detectionSources");
    env->CallObjectMethod(map, mapPut, key, sources);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(sources);
  }

  jobject languages = BuildPublicLanguageRowList(env, result.derivedLanguages);
  if (languages) {
    jstring key = env->NewStringUTF("languages");
    env->CallObjectMethod(map, mapPut, key, languages);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(languages);
  }
  PutString(env, map, mapPut, "quantization", result.quantization);

  PutPathsMap(env, map, mapPut, AudioTaggingModelPathsToStringMap(result.paths));
  return map;
}

}  // namespace sherpaonnx
