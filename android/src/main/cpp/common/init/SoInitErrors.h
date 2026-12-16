#pragma once

#include "SoInitError.h"

namespace sherpaonnx::so_init {

inline SoInitError CustomNeedsConcreteType(const std::string& choices) {
  return SoInitError::Invalid("modelType", "a custom init needs a concrete modelType: " + choices);
}

inline SoInitError CustomNeedsPaths() {
  return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
}

inline SoInitError AutoNeedsModelDir() {
  return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
}

inline SoInitError BadModelType(const std::string& choices, bool allowAuto) {
  return SoInitError::Invalid("modelType", "option 'modelType' must be " + choices +
                                             (allowAuto ? " (or auto)" : ""));
}

inline SoInitError DetectFailed(const std::string& modelDir, const std::string& detail,
                                const std::string& model) {
  return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                         detail.empty() ? "no " + model + " detected in " + modelDir : detail);
}

template <typename Kind, typename Parse, typename Choices>
SoInitError ParseKindOrError(const std::string& value, Parse parse, Choices choices,
                             bool allowAuto, Kind* out) {
  *out = parse(value);
  if (*out == Kind::kUnknown) return BadModelType(choices(), allowAuto);
  return {};
}

}  // namespace sherpaonnx::so_init
