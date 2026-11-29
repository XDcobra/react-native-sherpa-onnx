// Manual device check (not part of the host test): a C++ exception thrown inside
// the prebuilt libsherpa-onnx-c-api.so must be caught by a plain
// catch (const std::bad_alloc&) / catch (const std::exception&) in code built
// like the SDK (ANDROID_STL=c++_shared). That only works when the prebuilt
// libraries use the same libc++_shared.so; with a static libc++ in the engine
// libraries every library has its own std::type_info and only catch (...)
// matches.
//
// Build with the NDK against the shared libc++ and run on an arm64 device next
// to the rebuilt libsherpa-onnx-c-api.so, libsherpa-onnx-cxx-api.so,
// libonnxruntime.so, libc++_shared.so and a gtcrn denoiser model:
//
//   $NDK/toolchains/llvm/prebuilt/<host>/bin/aarch64-linux-android24-clang++ \
//       -std=c++17 -stdlib=libc++ \
//       -I<sdk>/android/src/main/cpp -I<sdk>/android/src/main/cpp/include \
//       device_foreign_exception_check.cpp -L<libs/arm64-v8a> \
//       -lsherpa-onnx-c-api -lsherpa-onnx-cxx-api -lonnxruntime -lc++_shared \
//       -o foreign_exception_check
//   adb shell 'cd /data/local/tmp/x && export LD_LIBRARY_PATH=. \
//       && ulimit -v 4000000 && ./foreign_exception_check gtcrn_simple.onnx'
//
// Expected with the shared libc++: every case prints a typed catch
// (bad_alloc / exception), never "unknown". Exit code 0.

#include <cstdio>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <vector>

#include "stt/sherpa-onnx-stt-native-guard.h"
#include "sherpa-onnx/c-api/c-api.h"

namespace {

// What the SDK wrappers do: typed catches first, catch (...) last.
std::string Classify(void (*fn)(void*), void* arg) {
  try {
    fn(arg);
    return "no exception";
  } catch (const std::bad_alloc& e) {
    return std::string("bad_alloc:") + e.what();
  } catch (const std::exception& e) {
    return std::string("exception:") + e.what();
  } catch (...) {
    return "UNKNOWN";
  }
}

struct RunArg {
  const SherpaOnnxOfflineSpeechDenoiser* denoiser;
  const float* samples;
  int n;
  int rate;
};

void RunDenoiser(void* p) {
  auto* a = static_cast<RunArg*>(p);
  SherpaOnnxOfflineSpeechDenoiserRun(a->denoiser, a->samples, a->n, a->rate);
}

void CreateBogus(void* p) {
  SherpaOnnxOfflineSpeechDenoiserConfig config;
  std::memset(&config, 0, sizeof config);
  config.model.gtcrn.model = static_cast<const char*>(p);
  config.model.num_threads = 1;
  config.model.provider = "cpu";
  SherpaOnnxCreateOfflineSpeechDenoiser(&config);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) return 2;  // <gtcrn model> <non-model file>
  int failures = 0;
  auto expect_typed = [&](const char* what, const std::string& r, const char* kind) {
    const bool ok = r.rfind(kind, 0) == 0;
    std::printf("%-34s -> %s%s\n", what, r.c_str(), ok ? "" : "   <== FAIL");
    if (!ok) ++failures;
  };

  // 1. The C API catches a model load failure itself and returns null: no
  // exception may leave it (informational line, not a pass/fail case).
  std::printf("%-34s -> %s\n", "load a non-model file", Classify(CreateBogus, argv[2]).c_str());

  SherpaOnnxOfflineSpeechDenoiserConfig config;
  std::memset(&config, 0, sizeof config);
  config.model.gtcrn.model = argv[1];
  config.model.num_threads = 1;
  config.model.provider = "cpu";
  const auto* denoiser = SherpaOnnxCreateOfflineSpeechDenoiser(&config);
  if (denoiser == nullptr) return 1;
  const int rate = SherpaOnnxOfflineSpeechDenoiserGetSampleRate(denoiser);
  std::vector<float> samples(16000, 0.1f);

  // 2. The engine sizes its own vectors from a count far larger than the
  // buffer and fails there, before it reads past the buffer: std::length_error
  // for the largest count, std::bad_alloc under an address-space limit.
  RunArg huge{denoiser, samples.data(), 0x7ffffff0, rate};
  expect_typed("run, count 0x7ffffff0", Classify(RunDenoiser, &huge), "exception:");
  RunArg big{denoiser, samples.data(), 0x20000000, rate};
  expect_typed("run, count 0x20000000 (ulimit -v)", Classify(RunDenoiser, &big), "bad_alloc:");

  // 3. The SDK's STT guard maps the same failure to STT_OUT_OF_MEMORY.
  sherpaonnx::SttNativeFailure failure;
  const bool ok = sherpaonnx::GuardSttNativeRun(&failure, [&] { RunDenoiser(&big); });
  std::printf("%-34s -> ok=%d code=[%s] msg=[%s]%s\n", "GuardSttNativeRun, 0x20000000", ok ? 1 : 0,
              failure.code.c_str(), failure.message.c_str(),
              failure.code == sherpaonnx::kSttErrorOutOfMemory ? "" : "   <== FAIL");
  if (failure.code != sherpaonnx::kSttErrorOutOfMemory) ++failures;

  SherpaOnnxDestroyOfflineSpeechDenoiser(denoiser);
  return failures == 0 ? 0 : 1;
}
