#pragma once

#include "compose/GpuDevice.h"
#include "compose/shaders/generated/ShaderSources.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/** The generated vertex and fragment stage of a program. */
struct ProgramSources {
  const shaders::ShaderSource* vert = nullptr;
  const shaders::ShaderSource* frag = nullptr;
};

/**
 * Stages of `program` from the generated set. False for the hand-written
 * external stages (`ExternalToRgb`, `ExternalYuvToRgb`), which only the GLES
 * backend has; they pair `kFullscreenVert` with `kExternalToRgbFragGles`.
 */
inline bool GeneratedSourcesFor(ShaderProgram program, ProgramSources* out) {
  using namespace shaders;
  switch (program) {
    case ShaderProgram::YuvToRgb:
      *out = {&kFullscreenVert, &kYuvToRgbFrag};
      return true;
    case ShaderProgram::YuvToRgbUint:
      *out = {&kFullscreenVert, &kYuvToRgbUintFrag};
      return true;
    case ShaderProgram::Draw:
      *out = {&kDrawVert, &kDrawFrag};
      return true;
    case ShaderProgram::Blur:
      *out = {&kFullscreenVert, &kBlurFrag};
      return true;
    case ShaderProgram::Colour:
      *out = {&kFullscreenVert, &kColourFrag};
      return true;
    case ShaderProgram::ToOutputY:
      *out = {&kFullscreenVert, &kToOutputYFrag};
      return true;
    case ShaderProgram::ToOutputUv:
      *out = {&kFullscreenVert, &kToOutputUvFrag};
      return true;
    case ShaderProgram::ToOutputRgba:
      *out = {&kFullscreenVert, &kToOutputRgbaFrag};
      return true;
    case ShaderProgram::ExternalToRgb:
    case ShaderProgram::ExternalYuvToRgb:
    default:
      return false;
  }
}

/** True for formats a shader reads as unsigned integers (usampler2D). */
inline bool IsIntegerFormat(TextureFormat f) {
  return f == TextureFormat::R16Uint || f == TextureFormat::Rg16Uint;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
