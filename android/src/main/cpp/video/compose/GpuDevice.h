#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The compositor's view of a GPU: what the renderer needs and nothing more.
 * G2 implements it with EGL + GLES 3.0 (Android) and Metal (iOS, macOS host);
 * the host tests use a recording fake. All calls come from one thread (the
 * compositor's); a backend owns its context or command queue.
 *
 * Handles are small ids, 0 = none. Releasing a resource that a submitted but
 * not yet completed command uses is allowed: the backend defers the real
 * release until that work completes.
 */

enum class TextureFormat {
  Rgba8,
  Rgba16F,
  Rgb10A2,
  R8,
  Rg8,
  R16,
  Rg16,
};

enum class TextureType {
  Tex2D,
  /** A decoder image the GPU samples in place (OES external / IOSurface plane). */
  External,
  /** A 3D LUT (RGBA16F, size^3). */
  Lut3D,
};

struct TextureDesc {
  TextureType type = TextureType::Tex2D;
  TextureFormat format = TextureFormat::Rgba8;
  int width = 0;
  int height = 0;
  /** Lut3D only. */
  int depth = 1;
  /** Can be a render target (canvas, intermediate RGB of a source). */
  bool renderable = false;
  bool linearFilter = true;
};

/** Rows of pixels for `UploadTexture`; `stride` in bytes, row 0 at the top. */
struct TextureUpload {
  const void* data = nullptr;
  size_t stride = 0;
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  /** Lut3D: the slice range. */
  int z = 0;
  int depth = 1;
};

/**
 * A decoder-owned image wrapped without a copy (G3): an Android SurfaceTexture
 * (one OES texture, the driver converts YUV, or YUV with `GL_EXT_YUV_target`)
 * or one plane of an iOS `CVPixelBuffer` through `CVMetalTextureCache`. The
 * decoder buffer itself stays alive through its lease, which the renderer
 * keeps in `InFlightFrames` until the submissions sampling it completed; the
 * backend keeps only its own wrapper (a `CVMetalTextureRef`) until the texture
 * is released.
 */
struct ExternalImageDesc {
  /** `SurfaceTexture` global ref / `CVPixelBufferRef`; backend-specific. */
  void* platformImage = nullptr;
  int plane = 0;
  TextureFormat format = TextureFormat::Rgba8;
  int width = 0;
  int height = 0;
  /** SurfaceTexture transform matrix (column-major 4x4), identity elsewhere. */
  float transform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

/** The compiled shader set (`compose/shaders`). */
enum class ShaderProgram {
  /** Planes (R8 / RG8 / R16 / RG16) -> RGB in the source's encoding. */
  YuvToRgb,
  /** Hand-written per backend: an OES external texture -> RGB (GLES only). */
  ExternalToRgb,
  /** One draw: transform, sample, colour stage, border, mask, opacity. */
  Draw,
  /** Separable blur pass (E23 background). */
  Blur,
  /** The colour stage alone, texture -> texture (tests, LUT previews). */
  Colour,
  /** Canvas -> Y plane / CbCr plane / RGBA for the encoder or display. */
  ToOutputY,
  ToOutputUv,
  ToOutputRgba,
};

enum class BlendMode {
  /** Overwrite (input stage, to_output, blur). */
  None,
  /** `dst = src + (1 - src.a) * dst` with premultiplied src. */
  PremultipliedOver,
};

struct PipelineDesc {
  ShaderProgram program = ShaderProgram::Draw;
  TextureFormat target = TextureFormat::Rgba8;
  BlendMode blend = BlendMode::None;
};

struct ClearColor {
  float r = 0;
  float g = 0;
  float b = 0;
  float a = 1;
};

/** Viewport / scissor in render-target pixels, top-left origin. */
struct RectI {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

/** One full-screen-triangle or quad draw with a pipeline. */
struct DrawQuadCmd {
  uint32_t pipeline = 0;
  /** Bound in order to the shader's texture slots 0..3. */
  uint32_t textures[4] = {0, 0, 0, 0};
  int textureCount = 0;
  /** The std140 uniform block of the program (`ShaderUniforms.h`). */
  const void* uniforms = nullptr;
  size_t uniformBytes = 0;
  RectI viewport;
};

/** Fence values increase with every submission; 0 = none. */
using FenceValue = uint64_t;

enum class Backend { Fake, Gles3, Metal };

/** What the device can do; probed once when it is created. */
struct GpuCaps {
  Backend backend = Backend::Fake;
  /** GLES: 30 for 3.0, 32 for 3.2. */
  int glesVersion = 0;
  /** `GL_EXT_color_buffer_half_float` (RGBA16F renderable on ES 3.0). */
  bool colorBufferHalfFloat = false;
  /** `GL_EXT_color_buffer_float` (RGBA16F / RGBA32F renderable). */
  bool colorBufferFloat = false;
  /** `GL_EXT_texture_norm16`: R16 / RG16 textures (10-bit uploads). */
  bool textureNorm16 = false;
  /** `GL_EXT_YUV_target`: raw YUV from an external texture. */
  bool yuvTarget = false;
  int maxTextureSize = 4096;
};

class GpuDevice {
 public:
  virtual ~GpuDevice() = default;

  virtual const GpuCaps& caps() const = 0;

  virtual Result<uint32_t> CreateTexture(const TextureDesc& desc) = 0;
  virtual Status UploadTexture(uint32_t texture, const TextureUpload& upload) = 0;
  /** Wraps a decoder image (no copy). Released like any texture. */
  virtual Result<uint32_t> ImportExternal(const ExternalImageDesc& desc) = 0;
  virtual void ReleaseTexture(uint32_t texture) = 0;

  /** A render target drawing into `texture` (created `renderable`). */
  virtual Result<uint32_t> CreateRenderTarget(uint32_t texture) = 0;
  virtual void ReleaseRenderTarget(uint32_t target) = 0;

  virtual Result<uint32_t> CreatePipeline(const PipelineDesc& desc) = 0;
  virtual void ReleasePipeline(uint32_t pipeline) = 0;

  /** Starts drawing into `target`; `clear` null = keep its content. */
  virtual Status BeginPass(uint32_t target, const ClearColor* clear) = 0;
  virtual Status DrawQuad(const DrawQuadCmd& cmd) = 0;
  virtual Status EndPass() = 0;

  /**
   * Hands everything recorded since the last submission to the GPU and
   * returns its fence. Never waits.
   */
  virtual Result<FenceValue> Submit() = 0;
  /** True once the submission with `fence` (and all before it) completed. */
  virtual bool IsComplete(FenceValue fence) = 0;
  /** Blocks up to `timeoutUs`; `VIDEO_TRY_AGAIN` on timeout. */
  virtual Status Wait(FenceValue fence, int64_t timeoutUs) = 0;

  /**
   * Asynchronous readback of a render target (stills, thumbnails, the
   * FFmpeg / API 24-25 encoder path): records a copy into a staging buffer
   * that the next `Submit` sends. The returned id is read with
   * `ReadPixels` once that submission completed.
   */
  virtual Result<uint32_t> RequestReadback(uint32_t target, const RectI& rect) = 0;
  /**
   * Copies a completed readback into `dst` (rows of `stride` bytes, row 0 at
   * the top, the target's format) and frees it. `VIDEO_TRY_AGAIN` while the
   * GPU is still on it.
   */
  virtual Status ReadPixels(uint32_t readback, void* dst, size_t stride) = 0;
};

/** Bytes per pixel of a texture format. */
inline int BytesPerPixel(TextureFormat f) {
  switch (f) {
    case TextureFormat::R8:
      return 1;
    case TextureFormat::Rg8:
    case TextureFormat::R16:
      return 2;
    case TextureFormat::Rgba16F:
      return 8;
    case TextureFormat::Rgba8:
    case TextureFormat::Rgb10A2:
    case TextureFormat::Rg16:
    default:
      return 4;
  }
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
