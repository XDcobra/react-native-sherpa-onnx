#pragma once

// Whether a shared library image is mapped in this process, for the QNN loader tests (pinned
// libraries stay, refusals load nothing).
#include <dlfcn.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>

namespace sherpa_onnx_test {

// RTLD_NOLOAD is the portable answer; dyld cannot find an image that way once a copy of the file
// was involved, so macOS asks its image list.
inline bool IsImageMapped(const std::filesystem::path& file) {
#ifdef __APPLE__
  const std::string real = std::filesystem::canonical(file).string();
  for (uint32_t i = 0; i < _dyld_image_count(); ++i) {
    const char* name = _dyld_get_image_name(i);
    if (name != nullptr && real == name) return true;
  }
  return false;
#else
  void* h = dlopen(file.c_str(), RTLD_NOW | RTLD_NOLOAD);
  if (h != nullptr) dlclose(h);
  return h != nullptr;
#endif
}

}  // namespace sherpa_onnx_test
