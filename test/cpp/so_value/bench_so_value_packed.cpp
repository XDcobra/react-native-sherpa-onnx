// Measure only conversion, using a real host VM. Each path allocates one Java row at a time,
// copies the same D floats and deletes its local ref. Building the input is outside the timer.
#include <gtest/gtest.h>
#include <jni.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "jni/jni_so_value.h"
#include "so_value_snapshot.h"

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
    for (int n : {1, 32, 128}) {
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
        auto array = env->NewFloatArray(d);
        if (array) env->SetFloatArrayRegion(array, 0, d, rows[i].AsFloat32Array().data());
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
  sherpaonnx::ReleaseSoValueJniCache(env);
  EXPECT_EQ(vm->DestroyJavaVM(), JNI_OK);
}
}  // namespace
