#pragma once

#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>

#include "ort/QnnRuntime.h"

namespace sherpa_onnx_test {

// Declare after the temporary directory owner so cleanup runs before the files disappear.
struct ScopedQnnRuntime {
  ScopedQnnRuntime() {
    if (const char* path = getenv("ADSP_LIBRARY_PATH")) old_path = path;
    sherpa_onnx::SetQnnLibrariesForTesting("", "");
  }
  ~ScopedQnnRuntime() {
    sherpa_onnx::beforeQnnPinForTesting = nullptr;
    sherpa_onnx::SetQnnLibrariesForTesting("", "");
    if (old_path) setenv("ADSP_LIBRARY_PATH", old_path->c_str(), 1);
    else unsetenv("ADSP_LIBRARY_PATH");
  }

  static sherpa_onnx::QnnPrepareOptions Install(const std::filesystem::path& dir) {
    std::filesystem::copy_file(QNN_STUB_LIB, dir / sherpa_onnx::kQnnBackendLibrary);
    std::filesystem::copy_file(QNN_STUB_LIB, dir / sherpa_onnx::kQnnSystemLibrary);
    sherpa_onnx::QnnPrepareOptions options;
    options.lib_dir = std::filesystem::canonical(dir).string();
    return options;
  }

  // Force a real prepare on another thread between the consumer reading and pinning the name.
  void PrepareBeforeNextPin(const sherpa_onnx::QnnPrepareOptions& options) {
    sherpa_onnx::beforeQnnPinForTesting = [this, options] {
      std::thread worker([&] { prepared = sherpa_onnx::PrepareQnnRuntime(options); });
      worker.join();
    };
  }

  std::optional<std::string> old_path;
  sherpa_onnx::QnnPrepareResult prepared;
};

}  // namespace sherpa_onnx_test
