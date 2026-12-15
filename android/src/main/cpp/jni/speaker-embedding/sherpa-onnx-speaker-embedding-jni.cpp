#include "sherpa-onnx-detect-jni-common.h"
#include "jni/jni_engine_registry.h"
#include "jni/jni_utf8.h"
#include "sherpa-onnx-speaker-embedding-init.h"
#include "sherpa-onnx-speaker-embedding-wrapper.h"
#include "speaker-embedding-registry.h"
#include "jni/offline_pcm_view.h"

#include <android/log.h>
#include <jni.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "jni/jni_common.h"

using sherpaonnx::NewHashMap;

#define SE_JNI_TAG "SherpaOnnxSpeakerEmbeddingJNI"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, SE_JNI_TAG, __VA_ARGS__)

namespace {

using sherpaonnx::kSpeakerEmbeddingCodes;
using sherpaonnx::kSpeakerEmbeddingManagerCodes;
using sherpaonnx::PutInt;
using sherpaonnx::SpeakerEmbeddingExtractorLease;
using sherpaonnx::SpeakerEmbeddingManagerLease;
using sherpaonnx::SpeakerEmbeddingExtractors;
using sherpaonnx::SpeakerEmbeddingManagers;

/** The lease of the extractor `instanceId`, or none after throwing the coded instance failure. */
SpeakerEmbeddingExtractorLease AcquireExtractorOrThrow(JNIEnv* env, jstring instanceId) {
  return sherpaonnx::JniAcquireOrThrow(env, SpeakerEmbeddingExtractors(), kSpeakerEmbeddingCodes,
                                       "speaker embedding extractor", instanceId);
}

/** The lease of the manager `managerId`, or none after throwing the coded instance failure. */
SpeakerEmbeddingManagerLease AcquireManagerOrThrow(JNIEnv* env, jstring managerId) {
  return sherpaonnx::JniAcquireOrThrow(env, SpeakerEmbeddingManagers(), kSpeakerEmbeddingManagerCodes,
                                       "speaker embedding manager", managerId);
}

jobject OkMap(JNIEnv* env, bool ok) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  sherpaonnx::PutBoolean(env, map, mapPut, "ok", ok);
  return map;
}

/** The embedding of a compute as a result map; a failed one carries its code and message. */
jobject ComputeResultMap(JNIEnv* env, const std::vector<float>& embedding,
                         const sherpaonnx::SpeakerEmbeddingExtractorWrapper& extractor,
                         int sampleRate = 0) {
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  const bool ok = !embedding.empty();
  sherpaonnx::PutBoolean(env, map, mapPut, "success", ok);
  // The rate of the buffer a buffer run read (the caller converts samples to time with it).
  if (sampleRate > 0) sherpaonnx::PutInt(env, map, mapPut, "sampleRate", sampleRate);
  if (!ok) {
    sherpaonnx::PutString(env, map, mapPut, "error",
                          extractor.lastError().empty() ? "Speaker embedding compute failed" : extractor.lastError());
    sherpaonnx::PutString(env, map, mapPut, "errorCode",
                          extractor.lastErrorCode().empty() ? "SPEAKER_EMBEDDING_COMPUTE_FAILED"
                                                            : extractor.lastErrorCode());
    return map;
  }
  jfloatArray embArray = env->NewFloatArray(static_cast<jsize>(embedding.size()));
  if (embArray) {
    env->SetFloatArrayRegion(embArray, 0, static_cast<jsize>(embedding.size()), embedding.data());
    jstring key = env->NewStringUTF("embedding");
    env->CallObjectMethod(map, mapPut, key, embArray);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(embArray);
  }
  return map;
}

}  // namespace

extern "C" {

// One call for the whole extractor init (jni/jni_engine_registry.h): the options are resolved first
// (a failure leaves the old engine untouched), then the shared registry re-inits the id and
// `quiesce.run()` stops the speaker identification pipeline of the extractor. Returns success with
// the model facts, or `code` (the speaker embedding code row) and `error`, with the provider
// fields either way.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeInitializeExtractor(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject options, jobject modelPaths,
    jobject quiesce) {
  using Config = sherpaonnx::SpeakerEmbeddingEngineConfig;
  using Result = sherpaonnx::SpeakerEmbeddingInitializeResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, SpeakerEmbeddingExtractors(), kSpeakerEmbeddingCodes, "speaker embedding extractor", SE_JNI_TAG,
      instanceId, options, modelPaths, quiesce, sherpaonnx::ResolveSpeakerEmbeddingInit,
      [](sherpaonnx::SpeakerEmbeddingExtractorWrapper& engine, const Config& config) {
        return engine.initialize(config);
      },
      [](const Result& r) { return sherpaonnx::SpeakerEmbeddingLoadError(r); },
      [](JNIEnv* e, jobject map, jmethodID put, const Config&, const Result& r) {
        sherpaonnx::PutString(e, map, put, "modelType", r.modelType);
        if (r.dim > 0) PutInt(e, map, put, "dim", r.dim);
      });
}

// The usable-engine checks of an id (under a lease): they throw coded
// SPEAKER_EMBEDDING_INVALID_ARGUMENT for a blank id and SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND for an
// id without a usable engine. They are the first step of every use, so the answer for the
// instance comes before any buffer check.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeCheckExtractor(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  AcquireExtractorOrThrow(env, instanceId);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeCheckManager(
    JNIEnv* env, jclass /* clazz */, jstring managerId) {
  AcquireManagerOrThrow(env, managerId);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeComputeEmbedding(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jfloatArray samples,
    jint sampleRate) {
  // The instance first (a coded throw), under a lease for the whole call.
  SpeakerEmbeddingExtractorLease extractor = AcquireExtractorOrThrow(env, instanceId);
  if (!extractor) return nullptr;
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;

  if (samples == nullptr || sampleRate <= 0) {
    sherpaonnx::PutBoolean(env, map, mapPut, "success", false);
    sherpaonnx::PutString(env, map, mapPut, "error", "invalid compute args");
    sherpaonnx::PutString(env, map, mapPut, "errorCode",
                          "SPEAKER_EMBEDDING_INVALID_ARGUMENT");
    return map;
  }

  jsize n = env->GetArrayLength(samples);
  std::vector<float> input(static_cast<size_t>(n));
  if (n > 0) {
    env->GetFloatArrayRegion(samples, 0, n, input.data());
  }
  return ComputeResultMap(env, extractor->computeFromSamples(input, sampleRate), *extractor);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeComputeEmbeddingFromBuffer(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jstring bufferId,
    jboolean hasRange, jdouble startSample, jdouble endSample, jstring operationId) {
  // An empty operation id registers nothing and can never be cancelled.
  sherpaonnx::cancel::ScopedCancel operation(sherpaonnx::JStringToUtf8(env, operationId),
                                             sherpaonnx::cancel::Early::kHonour);
  // The run registers before it leases (a destroy / re-init quiesce then sees every run that holds or
  // is about to hold a lease and cancels it: SPEAKER_EMBEDDING_CANCELLED, template v2.5); its stop
  // also cancels the operation's token, which the compute polls.
  const sherpaonnx::so_run::RunGuard run(sherpaonnx::SpeakerEmbeddingRuns(),
                                         sherpaonnx::JStringToUtf8(env, instanceId));
  run.Link(operation.token());
  // The instance first (a coded throw), under a lease for the whole run: the buffer view and the compute.
  SpeakerEmbeddingExtractorLease extractor = AcquireExtractorOrThrow(env, instanceId);
  if (!extractor) return nullptr;

  PaOfflineSampleView view;
  bool rangeEmpty = false;
  // A failed view throws the shared coded error (OfflineAudioViewError.h): a missing buffer is
  // SPEAKER_EMBEDDING_BUFFER_NOT_FOUND, a changed mapped file AUDIO_BUFFER_SOURCE_MODIFIED. The range
  // is clamped in C++ (so_clamp_sample_range), the bridge passes the raw numbers.
  if (!JniAcquireOfflineInputRangeOrThrow(env, so_offline_run::kSpeakerEmbedding, bufferId, hasRange,
                                          startSample, endSample, &view, &rangeEmpty)) {
    return nullptr;
  }
  if (rangeEmpty) {
    // A range without a sample: no embedding, no compute (not an error).
    jmethodID mapPut = nullptr;
    jobject map = NewHashMap(env, &mapPut);
    if (!map) return nullptr;
    sherpaonnx::PutBoolean(env, map, mapPut, "success", true);
    sherpaonnx::PutBoolean(env, map, mapPut, "rangeEmpty", true);
    sherpaonnx::PutInt(env, map, mapPut, "sampleRate", static_cast<jint>(view.sampleRate));
    return map;
  }
  if (view.sampleRate <= 0) {
    jmethodID mapPut = nullptr;
    jobject map = NewHashMap(env, &mapPut);
    if (!map) return nullptr;
    sherpaonnx::PutBoolean(env, map, mapPut, "success", false);
    sherpaonnx::PutString(env, map, mapPut, "error", "invalid compute args");
    sherpaonnx::PutString(env, map, mapPut, "errorCode",
                          "SPEAKER_EMBEDDING_INVALID_ARGUMENT");
    return map;
  }
  return ComputeResultMap(
      env,
      extractor->computeFromSamples(view.count > 0 ? view.data : nullptr, static_cast<int32_t>(view.count),
                                    view.sampleRate, operation.token().get()),
      *extractor, static_cast<int>(view.sampleRate));
}

// Whether the id has a usable engine in the shared registry (a lease taken and dropped at once).
JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeHasExtractor(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  return SpeakerEmbeddingExtractors().acquire(sherpaonnx::JStringToUtf8(env, instanceId)) ? JNI_TRUE
                                                                                          : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeHasManager(
    JNIEnv* env, jclass /* clazz */, jstring managerId) {
  return SpeakerEmbeddingManagers().acquire(sherpaonnx::JStringToUtf8(env, managerId)) ? JNI_TRUE : JNI_FALSE;
}

// Stops the cancellable computes of the extractor (the quiesce step of a re-init or a destroy runs
// it through the `quiesce` Runnable); they end as SPEAKER_EMBEDDING_CANCELLED.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeStopRuns(
    JNIEnv* env, jclass /* clazz */, jstring instanceId) {
  sherpaonnx::SpeakerEmbeddingRuns().StopAll(sherpaonnx::JStringToUtf8(env, instanceId));
}

// Destroy, deferred-free: the id is gone at once (a new use is SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND),
// `quiesce.run()` stops the speaker identification pipeline of the extractor and its computes, and the engine is
// released when its last running use ends (at once when none runs). Never waits, never busy.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeUnloadExtractor(
    JNIEnv* env, jclass /* clazz */, jstring instanceId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, SpeakerEmbeddingExtractors(), kSpeakerEmbeddingCodes,
                              "speaker embedding extractor", SE_JNI_TAG, instanceId, quiesce);
}

// A manager create takes its dimension as an option (`dim`, a whole number of at least 1; the
// shared Resolve checks it) and goes through the same registry steps as an extractor init.
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeCreateManager(
    JNIEnv* env, jclass /* clazz */, jstring managerId, jobject options, jobject quiesce) {
  using Config = sherpaonnx::SpeakerEmbeddingManagerConfig;
  using Result = sherpaonnx::SpeakerEmbeddingManagerLoadResult;
  return sherpaonnx::JniInitializeEngine<Config, Result>(
      env, SpeakerEmbeddingManagers(), kSpeakerEmbeddingManagerCodes, "speaker embedding manager", SE_JNI_TAG,
      managerId, options, /*modelPaths=*/nullptr, quiesce, sherpaonnx::ResolveSpeakerEmbeddingManagerInit,
      [](sherpaonnx::SpeakerEmbeddingManagerWrapper& engine, const Config& config) {
        return sherpaonnx::LoadSpeakerEmbeddingManager(engine, config);
      },
      [](const Result& r) { return sherpaonnx::SpeakerEmbeddingManagerLoadError(r); },
      [](JNIEnv*, jobject, jmethodID, const Config&, const Result&) {});
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeManagerAdd(
    JNIEnv* env, jclass /* clazz */, jstring managerId, jstring name,
    jfloatArray embeddings, jint count) {
  SpeakerEmbeddingManagerLease manager = AcquireManagerOrThrow(env, managerId);
  if (!manager) return nullptr;
  const std::string nameStr = sherpaonnx::JStringToUtf8(env, name);
  jsize n = embeddings != nullptr ? env->GetArrayLength(embeddings) : 0;
  std::vector<float> flat(static_cast<size_t>(n));
  if (n > 0) {
    env->GetFloatArrayRegion(embeddings, 0, n, flat.data());
  }
  return OkMap(env, manager->add(nameStr, flat, count));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeManagerRemove(
    JNIEnv* env, jclass /* clazz */, jstring managerId, jstring name) {
  SpeakerEmbeddingManagerLease manager = AcquireManagerOrThrow(env, managerId);
  if (!manager) return nullptr;
  return OkMap(env, manager->remove(sherpaonnx::JStringToUtf8(env, name)));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeManagerSearch(
    JNIEnv* env, jclass /* clazz */, jstring managerId, jfloatArray embedding,
    jfloat threshold) {
  SpeakerEmbeddingManagerLease manager = AcquireManagerOrThrow(env, managerId);
  if (!manager) return nullptr;
  jsize n = embedding != nullptr ? env->GetArrayLength(embedding) : 0;
  std::vector<float> emb(static_cast<size_t>(n));
  if (n > 0) {
    env->GetFloatArrayRegion(embedding, 0, n, emb.data());
  }
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  sherpaonnx::PutString(env, map, mapPut, "name", manager->search(emb, threshold));
  return map;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeManagerVerify(
    JNIEnv* env, jclass /* clazz */, jstring managerId, jstring name,
    jfloatArray embedding, jfloat threshold) {
  SpeakerEmbeddingManagerLease manager = AcquireManagerOrThrow(env, managerId);
  if (!manager) return nullptr;
  const std::string nameStr = sherpaonnx::JStringToUtf8(env, name);
  jsize n = embedding != nullptr ? env->GetArrayLength(embedding) : 0;
  std::vector<float> emb(static_cast<size_t>(n));
  if (n > 0) {
    env->GetFloatArrayRegion(embedding, 0, n, emb.data());
  }
  return OkMap(env, manager->verify(nameStr, emb, threshold));
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeManagerContains(
    JNIEnv* env, jclass /* clazz */, jstring managerId, jstring name) {
  SpeakerEmbeddingManagerLease manager = AcquireManagerOrThrow(env, managerId);
  if (!manager) return nullptr;
  return OkMap(env, manager->contains(sherpaonnx::JStringToUtf8(env, name)));
}

JNIEXPORT jint JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeManagerNumSpeakers(
    JNIEnv* env, jclass /* clazz */, jstring managerId) {
  SpeakerEmbeddingManagerLease manager = AcquireManagerOrThrow(env, managerId);
  if (!manager) return 0;
  return manager->numSpeakers();
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeManagerAllSpeakerNames(
    JNIEnv* env, jclass /* clazz */, jstring managerId) {
  SpeakerEmbeddingManagerLease manager = AcquireManagerOrThrow(env, managerId);
  if (!manager) return nullptr;
  const std::vector<std::string> names = manager->allSpeakers();
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;

  jclass listClass = env->FindClass("java/util/ArrayList");
  if (!listClass) return map;
  jmethodID listInit = env->GetMethodID(listClass, "<init>", "()V");
  jmethodID listAdd =
      env->GetMethodID(listClass, "add", "(Ljava/lang/Object;)Z");
  jobject arr = env->NewObject(listClass, listInit);
  if (arr && listAdd) {
    for (const auto& n : names) {
      jstring js = sherpaonnx::NewJStringUtf8(env, n);
      if (js) {
        env->CallBooleanMethod(arr, listAdd, js);
        env->DeleteLocalRef(js);
      }
    }
    jstring key = env->NewStringUTF("names");
    env->CallObjectMethod(map, mapPut, key, arr);
    env->DeleteLocalRef(key);
  }
  if (arr) env->DeleteLocalRef(arr);
  env->DeleteLocalRef(listClass);
  return map;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeManagerGetEmbedding(
    JNIEnv* env, jclass /* clazz */, jstring managerId, jstring name) {
  SpeakerEmbeddingManagerLease manager = AcquireManagerOrThrow(env, managerId);
  if (!manager) return nullptr;
  const std::optional<std::vector<float>> embedding =
      manager->getEmbedding(sherpaonnx::JStringToUtf8(env, name));
  jmethodID mapPut = nullptr;
  jobject map = NewHashMap(env, &mapPut);
  if (!map) return nullptr;
  jstring key = env->NewStringUTF("embedding");
  if (!key) return map;
  if (embedding.has_value()) {
    jfloatArray embArray =
        env->NewFloatArray(static_cast<jsize>(embedding->size()));
    if (embArray) {
      if (!embedding->empty()) {
        env->SetFloatArrayRegion(embArray, 0,
                                 static_cast<jsize>(embedding->size()),
                                 embedding->data());
      }
      env->CallObjectMethod(map, mapPut, key, embArray);
      env->DeleteLocalRef(embArray);
    }
  } else {
    env->CallObjectMethod(map, mapPut, key, nullptr);
  }
  env->DeleteLocalRef(key);
  return map;
}

// Destroy of a manager, deferred-free like an extractor: `quiesce.run()` stops the speaker
// identification pipelines that label with it.
JNIEXPORT void JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeDestroyManager(
    JNIEnv* env, jclass /* clazz */, jstring managerId, jobject quiesce) {
  sherpaonnx::JniUnloadEngine(env, SpeakerEmbeddingManagers(), kSpeakerEmbeddingManagerCodes,
                              "speaker embedding manager", SE_JNI_TAG, managerId, quiesce);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_speakerembedding_facade_SherpaOnnxSpeakerEmbeddingHelper_nativeShutdownAll(
    JNIEnv* /* env */, jclass /* clazz */) {
  sherpaonnx::JniStopRunsForShutdown(SE_JNI_TAG, [] { sherpaonnx::SpeakerEmbeddingRuns().StopEverything(); });
  sherpaonnx::JniShutdownAll(SE_JNI_TAG ":extractors", SpeakerEmbeddingExtractors());
  sherpaonnx::JniShutdownAll(SE_JNI_TAG ":managers", SpeakerEmbeddingManagers());
}

}  // extern "C"
