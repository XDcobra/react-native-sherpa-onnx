#pragma once

#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <sys/stat.h>
#if !defined(_WIN32)
#include <dirent.h>
#endif

namespace sherpaonnx {

// Prefer conventional names, then family-specific names, then the first model
// in lexical order. Pass unresolved paths through for the engine's diagnostics.
inline std::string ResolveModelFileInDir(const std::string& path,
                                         std::initializer_list<const char*> extraNames = {}) {
  struct stat st;
  if (path.empty() || stat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return path;
  const std::initializer_list<const char*> standard = {
      "model.onnx", "model.ort", "model.int8.onnx", "model.int8.ort",
      "model.fp16.onnx", "model.fp16.ort", "model.int4.onnx", "model.int4.ort",
      "model.uint8.onnx", "model.uint8.ort", "model.bf16.onnx", "model.bf16.ort"};
  for (const auto& names : {standard, extraNames}) {
    for (const char* name : names) {
      std::string candidate = path + "/" + name;
      if (stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode)) return candidate;
    }
  }
#if !defined(_WIN32)
  std::unique_ptr<DIR, decltype(&closedir)> dir(opendir(path.c_str()), &closedir);
  if (dir) {
    std::string first;
    while (auto* entry = readdir(dir.get())) {
      std::string name = entry->d_name;
      if ((name.size() > 5 && name.compare(name.size() - 5, 5, ".onnx") == 0) ||
          (name.size() > 4 && name.compare(name.size() - 4, 4, ".ort") == 0)) {
        if (first.empty() || name < first) first = std::move(name);
      }
    }
    if (!first.empty()) return path + "/" + first;
  }
#endif
  return path;
}

}  // namespace sherpaonnx
