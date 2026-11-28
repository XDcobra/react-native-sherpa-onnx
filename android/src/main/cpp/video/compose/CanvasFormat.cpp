#include "compose/CanvasFormat.h"

#include <string>

namespace sherpa_onnx {
namespace video {
namespace compose {

bool HalfFloatRenderable(const GpuCaps& caps) {
  switch (caps.backend) {
    case Backend::Metal:
      return true;
    case Backend::Gles3:
      // Core in ES 3.2; on ES 3.0 / 3.1 only with one of the extensions.
      return caps.glesVersion >= 32 || caps.colorBufferHalfFloat || caps.colorBufferFloat;
    case Backend::Fake:
    default:
      return caps.colorBufferHalfFloat || caps.colorBufferFloat;
  }
}

TextureFormat SelectCanvasFormat(const GpuCaps& caps, int outputBitDepth) {
  if (outputBitDepth <= 8) {
    return TextureFormat::Rgba8;
  }
  return HalfFloatRenderable(caps) ? TextureFormat::Rgba16F : TextureFormat::Rgb10A2;
}

Status SelectPlaneFormats(const GpuCaps& caps, int bitDepth, TextureFormat* luma,
                          TextureFormat* chroma) {
  if (bitDepth == 8) {
    *luma = TextureFormat::R8;
    *chroma = TextureFormat::Rg8;
    return Status::Ok();
  }
  if (bitDepth == 10) {
    if (caps.backend == Backend::Metal || caps.textureNorm16) {
      *luma = TextureFormat::R16;
      *chroma = TextureFormat::Rg16;
      return Status::Ok();
    }
    // GLES without EXT_texture_norm16: the same 16-bit samples as integers.
    *luma = TextureFormat::R16Uint;
    *chroma = TextureFormat::Rg16Uint;
    return Status::Ok();
  }
  return Status::Fail(kErrCodecUnsupported,
                      "plane bit depth " + std::to_string(bitDepth));
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
