#pragma once

#include <string_view>

namespace sherpaonnx {

// Both inputs must already be canonical absolute paths. A file must be a
// descendant, never the base directory itself. Mirrored in FileIOPaths.kt.
inline bool PathInside(std::string_view base, std::string_view path) noexcept {
  if (base.empty() || base.front() != '/' || path.size() <= base.size()) return false;
  return path.compare(0, base.size(), base) == 0 &&
         (base == "/" || path[base.size()] == '/');
}

}  // namespace sherpaonnx
