#include "PyannoteResultJsValue.h"
#include "jni/jni_result.h"
#include "jni/jni_utf8.h"

#include <jni.h>

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using sherpaonnx::JStringToUtf8;

namespace {

std::mutex g_mutex;
std::unordered_map<
    std::string,
    std::shared_ptr<sherpaonnx::diarization::PyannoteSegmentationSession>>
    g_instances;

std::shared_ptr<sherpaonnx::diarization::PyannoteSegmentationSession>
LookupSession(const std::string& id) {
  std::lock_guard<std::mutex> lock(g_mutex);
  auto it = g_instances.find(id);
  if (it == g_instances.end() || !it->second) {
    return nullptr;
  }
  return it->second;
}

so::Value Status(bool ok, std::string error = {}) {
  auto out = so::Value::MakeMap();
  out.Set("ok", so::Value::Bool(ok));
  if (!ok) out.Set("error", so::Value::String(std::move(error)));
  return out;
}

}  // namespace

extern "C" {

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_segment_core_PyannoteSegmentationRuntime_nativeCreatePyannoteRuntime(
    JNIEnv* env, jclass /*clazz*/, jstring jInstanceId, jstring jModelPath,
    jfloat windowShiftRatio, jfloat minDurationOn, jfloat minDurationOff,
    jint numThreads) {
  std::string instanceId;
  std::shared_ptr<sherpaonnx::diarization::PyannoteSegmentationSession> session;
  jobject payload = sherpaonnx::JniResult(env, "Pyannote create", [&] {
    instanceId = JStringToUtf8(env, jInstanceId);
    const std::string modelPath = JStringToUtf8(env, jModelPath);
    if (instanceId.empty() || modelPath.empty()) {
      return Status(false, "instanceId and modelPath are required");
    }

    auto candidate =
        std::make_shared<sherpaonnx::diarization::PyannoteSegmentationSession>();
    sherpaonnx::diarization::PyannoteSegOptions options;
    options.model_path = modelPath;
    options.window_shift_ratio =
        windowShiftRatio > 0.f ? windowShiftRatio : 0.1f;
    options.min_duration_on = minDurationOn;
    options.min_duration_off = minDurationOff;
    options.num_threads = numThreads > 0 ? numThreads : 1;

    auto st = candidate->Initialize(options);
    if (!st.ok) {
      return Status(false, st.message.empty() ? (st.code.empty() ? "error" : st.code) : st.message);
    }

    session = std::move(candidate);
    return Status(true);
  });
  if (payload && session && !sherpaonnx::JniGuardNativeRun(env, "Publish Pyannote session", [&] {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_instances[instanceId] = std::move(session);
      })) {
    env->DeleteLocalRef(payload);
    return nullptr;
  }
  return payload;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_segment_core_PyannoteSegmentationRuntime_nativeProcessPyannoteRuntime(
    JNIEnv* env, jclass /*clazz*/, jstring jInstanceId, jfloatArray jSamples,
    jint sampleRate) {
  return sherpaonnx::JniResult(env, "Pyannote process", [&] {
    const std::string instanceId = JStringToUtf8(env, jInstanceId);
    auto session = LookupSession(instanceId);
    if (!session) {
      return Status(false, "session not found");
    }

    if (jSamples == nullptr) {
      return Status(false, "samples required");
    }

    const jsize n = env->GetArrayLength(jSamples);
    jfloat* samples = env->GetFloatArrayElements(jSamples, nullptr);
    if (samples == nullptr) {
      return Status(false, "failed to read samples");
    }

    auto releaseSamples = [env, jSamples](jfloat* values) {
      env->ReleaseFloatArrayElements(jSamples, values, JNI_ABORT);
    };
    std::unique_ptr<jfloat, decltype(releaseSamples)> pcm(samples, releaseSamples);
    std::vector<sherpaonnx::diarization::PyannoteSpeechSpan> spans;
    auto st = session->ProcessMono(pcm.get(), static_cast<int32_t>(n), sampleRate, &spans);
    pcm.reset();

    if (!st.ok) {
      return Status(false, st.message.empty() ? (st.code.empty() ? "error" : st.code) : st.message);
    }

    return sherpaonnx::diarization::BuildPyannoteSpansJsValue(spans);
  });
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_segment_core_PyannoteSegmentationRuntime_nativeRelease(
    JNIEnv* env, jclass /*clazz*/, jstring jInstanceId) {
  sherpaonnx::JniGuardNativeRun(env, "release segmentation session", [&] {
    const std::string instanceId = JStringToUtf8(env, jInstanceId);
    if (instanceId.empty()) {
      return;
    }
    std::shared_ptr<sherpaonnx::diarization::PyannoteSegmentationSession>
        doomed;
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      auto it = g_instances.find(instanceId);
      if (it != g_instances.end()) {
        doomed = std::move(it->second);
        g_instances.erase(it);
      }
    }
    if (doomed) {
      doomed->Release();
    }
  });
}

}  // extern "C"
