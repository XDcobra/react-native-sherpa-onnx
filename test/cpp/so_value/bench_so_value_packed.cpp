// Real host JVM. Time complete result construction and conversion separately from bare
// array conversion. Both measurements exclude inference and input fixture creation.
#include <gtest/gtest.h>
#include <jni.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

#include "diarization/DiarizationJsValue.h"
#include "jni/jni_so_value.h"
#include "speaker-embedding/SpeakerEmbeddingJsValue.h"
#include "so_value_snapshot.h"
#include "alignment/AlignmentJsValue.h"
#include "stt/SttResultJsValue.h"
#include "tts/TtsResultJsValue.h"

namespace {
using so::Value;

TEST(SoValuePacked, CompactSnapshots) {
  EXPECT_EQ(so_test::ExpectedSnapshot(Value::Float32Array({})), "f32:[0]");
  EXPECT_EQ(so_test::ExpectedSnapshot(Value::Int32Array({-3, 2, 7})), "i32:[3,-3,7]");
  EXPECT_EQ(so_test::ExpectedSnapshot(Value::Float32Array(std::vector<float>(65536, 0.5f))),
            "f32:[65536,0.5,0.5]");
}

template <class Convert>
double BatchNs(JNIEnv* env, int rows, int repetitions, Convert convert) {
  const auto start = std::chrono::steady_clock::now();
  for (int rep = 0; rep < repetitions; ++rep) {
    for (int i = 0; i < rows; ++i) {
      jobject row = convert(i);
      if (!row) return -1;
      env->DeleteLocalRef(row);
    }
  }
  auto elapsed = std::chrono::steady_clock::now() - start;
  return std::chrono::duration<double, std::nano>(elapsed).count() / repetitions;
}

double Median(std::vector<double>& times) {
  std::sort(times.begin(), times.end());
  return times[times.size() / 2];
}

// b1cfea002 success paths, including the per-result class/method lookups and per-row
// Integer.valueOf lookup. Both sides run inside the same simulated JNI local frame.
using Clusters = std::vector<sherpaonnx::DiarizationClusterEmbeddingDto>;

template <class T>
T Checked(JNIEnv* env, T ref) {
  if (env->ExceptionCheck() || !ref) throw std::runtime_error("JNI benchmark allocation or lookup failed");
  return ref;
}

void HandPut(JNIEnv* env, jobject map, jmethodID put, const char* name, jobject value) {
  auto key = Checked(env, env->NewStringUTF(name));
  env->CallObjectMethod(map, put, key, value);
  if (env->ExceptionCheck()) throw std::runtime_error("HashMap.put failed");
  env->DeleteLocalRef(key);
  env->DeleteLocalRef(value);
}

jobject HandResult(JNIEnv* env, const Clusters& rows, bool compute) {
  auto mapClass = Checked(env, env->FindClass("java/util/HashMap"));
  auto init = Checked(env, env->GetMethodID(mapClass, "<init>", "()V"));
  auto put = Checked(env, env->GetMethodID(mapClass, "put",
                                           "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;"));
  jobject list = nullptr;
  jmethodID add = nullptr;
  if (!compute) {
    auto cls = Checked(env, env->FindClass("java/util/ArrayList"));
    auto ctor = Checked(env, env->GetMethodID(cls, "<init>", "()V"));
    add = Checked(env, env->GetMethodID(cls, "add", "(Ljava/lang/Object;)Z"));
    list = Checked(env, env->NewObject(cls, ctor));
    env->DeleteLocalRef(cls);
  }
  for (const auto& row : rows) {
    auto map = Checked(env, env->NewObject(mapClass, init));
    if (compute) {
      auto cls = Checked(env, env->FindClass("java/lang/Boolean"));
      auto box = Checked(env, env->GetStaticMethodID(cls, "valueOf", "(Z)Ljava/lang/Boolean;"));
      HandPut(env, map, put, "success", Checked(env, env->CallStaticObjectMethod(cls, box, JNI_TRUE)));
      env->DeleteLocalRef(cls);
    }
    auto cls = Checked(env, env->FindClass("java/lang/Integer"));
    auto box = Checked(env, env->GetStaticMethodID(cls, "valueOf", "(I)Ljava/lang/Integer;"));
    HandPut(env, map, put, compute ? "sampleRate" : "speaker",
            Checked(env, env->CallStaticObjectMethod(cls, box, compute ? 16000 : row.speaker)));
    env->DeleteLocalRef(cls);
    const jsize dim = static_cast<jsize>(row.embedding.size());
    auto floats = Checked(env, env->NewFloatArray(dim));
    env->SetFloatArrayRegion(floats, 0, dim, row.embedding.data());
    if (env->ExceptionCheck()) throw std::runtime_error("float[] copy failed");
    HandPut(env, map, put, "embedding", floats);
    if (compute) return map;
    env->CallBooleanMethod(list, add, map);
    if (env->ExceptionCheck()) throw std::runtime_error("ArrayList.add failed");
    env->DeleteLocalRef(map);
  }
  return list;
}

void MeasureResults(JNIEnv* env, int dim, int n, bool compute, bool checkTiming) {
  Clusters rows;
  for (int i = 0; i < n; ++i) rows.push_back({i, std::vector<float>(dim, 0.5f)});
  const int reps = 2048 / n;
  auto measure = [&](bool packed) {
    // Each result owns its vectors, as returned by inference. Exclude fixture creation.
    std::vector<Clusters> inputs(reps, rows);
    const auto start = std::chrono::steady_clock::now();
    for (int rep = 0; rep < reps; ++rep) {
      if (env->PushLocalFrame(16) < 0) throw std::runtime_error("local frame failed");
      auto& input = inputs.back();
      jobject out;
      try {
        if (!packed) {
          out = HandResult(env, input, compute);
        } else {
          auto value = compute ? sherpaonnx::BuildSpeakerEmbeddingJsValue(std::move(input[0].embedding))
                               : sherpaonnx::BuildDiarizationClusterEmbeddingsJsValue(std::move(input));
          if (compute) {
            value.Set("success", Value::Bool(true));
            value.Set("sampleRate", Value::Int(16000));
          }
          out = sherpaonnx::SoValueToJObject(env, value);
        }
        Checked(env, out);
      } catch (...) {
        env->PopLocalFrame(nullptr);
        throw;
      }
      env->PopLocalFrame(nullptr);
      inputs.pop_back();
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    return std::chrono::duration<double, std::nano>(elapsed).count() / reps;
  };
  std::vector<double> manualTimes, packedTimes;
  for (int round = 0; round < 17; ++round) {
    const bool packedFirst = round % 2;
    const auto first = measure(packedFirst);
    const auto second = measure(!packedFirst);
    ASSERT_GT(first, 0);
    ASSERT_GT(second, 0);
    if (round >= 2) {
      manualTimes.push_back(packedFirst ? second : first);
      packedTimes.push_back(packedFirst ? first : second);
    }
  }
  const double hand = Median(manualTimes), packed = Median(packedTimes);
  std::printf("%s D=%d N=%d ns/result hand=%.0f packed=%.0f\n",
              compute ? "compute" : "clusters", dim, n, hand, packed);
  if (checkTiming) EXPECT_LE(packed, hand * 1.25 + 40 * n);
}

// Measure construction plus JNI conversion. Make a fresh DTO for each move outside the timer.
template <class Input, class Build>
void MeasureWorker(JNIEnv* env, const char* name, const Input& fixture, Build build) {
  constexpr int reps = 64;
  std::vector<double> times;
  for (int round = 0; round < 11; ++round) {
    std::vector<Input> batch(reps, fixture);
    const auto start = std::chrono::steady_clock::now();
    for (auto& input : batch) {
      auto value = build(std::move(input));
      auto map = Checked(env, sherpaonnx::SoValueToJObject(env, value));
      env->DeleteLocalRef(map);
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    if (round >= 2) times.push_back(std::chrono::duration<double, std::nano>(elapsed).count() / reps);
  }
  std::printf("%s ns/result=%.0f nodes=%zu\n", name, Median(times), build(fixture).CountNodes());
}

void MeasureSpeechResults(JNIEnv* env) {
  using namespace sherpaonnx;
  SttRecognitionResult offline;
  offline.text = "speech";
  offline.tokens.resize(128, "word");
  offline.timestampsUs.resize(128, 4294967297LL);
  offline.durationsUs.resize(128, 125000);
  MeasureWorker(env, "offline_stt_128", offline, [](SttRecognitionResult result) {
    auto value = BuildSttRecognitionJsValue(std::move(result));
    value.Set("success", Value::Bool(true));
    return value;
  });
  OnlineSttStreamResult online{offline.text, offline.tokens, offline.timestampsUs, 0};
  MeasureWorker(env, "online_stt_128", online, BuildOnlineSttResultJsValue);
  TtsWrapper::AudioResult audio{std::vector<float>(22050), 22050, {}, {}};
  MeasureWorker(env, "tts_22050", audio, [](TtsWrapper::AudioResult result) {
    auto value = BuildTtsGeneratedJsValue(std::move(result));
    value.Set("success", Value::Bool(true));
    return value;
  });
  sherpa_onnx::alignment::AlignmentResult slice;
  slice.timing_mode = "aligned";
  slice.subtitles.resize(32, {"word", 0, 1});
  MeasureWorker(env, "alignment_slice_32", slice, [](const auto& result) {
    return BuildAlignmentResultValue(result);
  });
  MeasureWorker(env, "alignment_written_32", slice, [](const auto& result) {
    return BuildAlignmentResultValue(result, "seg_off_1", "word");
  });
  sherpa_onnx::alignment::ForcedCtcResult ctc;
  ctc.tokens.resize(32, {"word", 0, 1});
  MeasureWorker(env, "alignment_ctc_32", ctc, BuildForcedCtcResultValue);
}

TEST(SoValuePacked, ConvertRows) {
  // Run SHERPA_ONNX_HOST_CHECK_PACKED_TIMING=1 on an idle host to enforce the time budget.
  // CI still checks array allocation, conversion and node counts on every run.
  const char* setting = std::getenv("SHERPA_ONNX_HOST_CHECK_PACKED_TIMING");
  const bool checkTiming = setting && std::strcmp(setting, "1") == 0;
  JavaVM* vm = nullptr;
  JNIEnv* env = nullptr;
  JavaVMOption options[] = {{const_cast<char*>("-Xmx128m"), nullptr},
                            {const_cast<char*>("-XX:-UsePerfData"), nullptr}};
  JavaVMInitArgs args{JNI_VERSION_1_8, 2, options, JNI_TRUE};
  ASSERT_EQ(JNI_CreateJavaVM(&vm, reinterpret_cast<void**>(&env), &args), JNI_OK);
  for (int d : {192, 512}) {
    MeasureResults(env, d, 1, true, checkTiming);
    for (int n : {1, 32, 128}) {
      MeasureResults(env, d, n, false, checkTiming);
      Value packed = Value::MakeArray();
      Value doubles = Value::MakeArray();
      for (int i = 0; i < n; ++i) {
        std::vector<float> row(d, 0.5f);
        Value boxed = Value::MakeArray();
        boxed.Reserve(d);
        for (float x : row) boxed.Push(Value::Double(x));
        doubles.Push(std::move(boxed));
        packed.Push(Value::Float32Array(std::move(row)));
      }
      EXPECT_EQ(packed.CountNodes(), 1u + n);
      EXPECT_EQ(doubles.CountNodes(), 1u + n * (1 + d));
      const auto& rows = packed.AsArray();
      const auto& scalar = doubles.AsArray();
      const auto manual = [&](int i) {
        auto array = Checked(env, env->NewFloatArray(d));
        env->SetFloatArrayRegion(array, 0, d, rows[i].AsFloat32Array().data());
        if (env->ExceptionCheck()) {
          env->DeleteLocalRef(array);
          throw std::runtime_error("float[] copy failed");
        }
        return array;
      };
      const auto convert = [&](int i) { return sherpaonnx::SoValueToJObject(env, rows[i]); };
      const auto box = [&](int i) { return sherpaonnx::SoValueToJObject(env, scalar[i]); };
      // Alternate first mover and discard two warmups. Keep GC pauses out of the median.
      std::vector<double> manualTimes, packedTimes, boxedTimes;
      for (int round = 0; round < 17; ++round) {
        double a, b;
        if (round % 2) {
          a = BatchNs(env, n, 4096 / n, manual);
          b = BatchNs(env, n, 4096 / n, convert);
        } else {
          b = BatchNs(env, n, 4096 / n, convert);
          a = BatchNs(env, n, 4096 / n, manual);
        }
        double slow = BatchNs(env, n, std::max(1, 128 / n), box);
        ASSERT_GT(a, 0);
        ASSERT_GT(b, 0);
        ASSERT_GT(slow, 0);
        if (round >= 2) {
          manualTimes.push_back(a);
          packedTimes.push_back(b);
          boxedTimes.push_back(slow);
        }
      }
      const double hand = Median(manualTimes), bulk = Median(packedTimes), boxed = Median(boxedTimes);
      std::printf("D=%d N=%d ns/batch hand=%.0f packed=%.0f doubles=%.0f nodes=%zu/%zu\n",
                  d, n, hand, bulk, boxed, packed.CountNodes(), doubles.CountNodes());
      // Allow 25% for VM allocation/GC jitter plus 40 ns/row for checked JNI calls and dispatch.
      if (checkTiming) {
        EXPECT_LE(bulk, hand * 1.25 + 40 * n);
      }
    }
  }
  MeasureSpeechResults(env);
  sherpaonnx::ReleaseSoValueJniCache(env);
  EXPECT_EQ(vm->DestroyJavaVM(), JNI_OK);
}
}  // namespace
