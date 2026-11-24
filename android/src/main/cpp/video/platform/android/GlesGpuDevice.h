#pragma once

#ifdef __ANDROID__

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <map>
#include <memory>
#include <string>

#include "compose/GpuDevice.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

struct GlesDeviceOptions {
  /** Share objects with this context (encoder / preview surfaces, G4 / G6). */
  EGLContext shareContext = EGL_NO_CONTEXT;
  /** Tests: behave as without GL_EXT_texture_norm16 (integer planes). */
  bool disableNorm16 = false;
};

/**
 * The compositor's GpuDevice on EGL + OpenGL ES 3.0. It owns one EGL context
 * with a 1x1 pbuffer (or no surface where `EGL_KHR_surfaceless_context`
 * exists) for offscreen work; window surfaces for encoders and the preview
 * attach to the same context later (G4 / G6). Every call must come from one
 * thread; the context is made current on it when needed.
 *
 * Render targets are textures in framebuffers. GLES puts NDC y = -1 at row 0
 * of a texture, so `caps().renderTargetFlipY` is true and the vertex stages
 * flip; uploads, sampling and readback then all keep row 0 at the top.
 * Bindings are assigned by name after linking (GLSL ES 3.00 has no binding
 * qualifiers), samplers are sampler objects per texture unit, uniforms one
 * buffer per binding. Fences are `glFenceSync`; readbacks go through a pixel
 * buffer object and are mapped once their fence completed.
 */
class GlesGpuDevice final : public GpuDevice {
 public:
  /** `VIDEO_GPU_UNAVAILABLE` without an OpenGL ES 3.0 context. */
  static Result<std::unique_ptr<GlesGpuDevice>> Create(const GlesDeviceOptions& options = {});
  ~GlesGpuDevice() override;

  const GpuCaps& caps() const override { return caps_; }

  Result<uint32_t> CreateTexture(const TextureDesc& desc) override;
  Status UploadTexture(uint32_t texture, const TextureUpload& upload) override;
  Result<uint32_t> ImportExternal(const ExternalImageDesc& desc) override;
  void ReleaseTexture(uint32_t texture) override;

  Result<uint32_t> CreateRenderTarget(uint32_t texture) override;
  void ReleaseRenderTarget(uint32_t target) override;

  Result<uint32_t> CreatePipeline(const PipelineDesc& desc) override;
  void ReleasePipeline(uint32_t pipeline) override;

  Status BeginPass(uint32_t target, const ClearColor* clear) override;
  Status DrawQuad(const DrawQuadCmd& cmd) override;
  Status EndPass() override;

  Result<FenceValue> Submit() override;
  bool IsComplete(FenceValue fence) override;
  Status Wait(FenceValue fence, int64_t timeoutUs) override;

  Result<uint32_t> RequestReadback(uint32_t target, const RectI& rect) override;
  Status ReadPixels(uint32_t readback, void* dst, size_t stride) override;

  /** The GL name of a texture (G3: a SurfaceTexture attaches to an external one). */
  GLuint GlName(uint32_t texture) const;
  EGLDisplay eglDisplay() const { return display_; }
  EGLContext eglContext() const { return context_; }
  /** The EGL extension string, for the capability report. */
  const std::string& eglExtensions() const { return eglExtensions_; }
  bool HasGlExtension(const char* name) const;

 private:
  GlesGpuDevice() = default;
  Status Init(const GlesDeviceOptions& options);
  bool MakeCurrent();

  struct Tex {
    GLuint name = 0;
    GLenum target = GL_TEXTURE_2D;
    TextureDesc desc;
  };
  struct Target {
    GLuint fbo = 0;
    uint32_t texture = 0;
  };
  struct Pipe {
    GLuint program = 0;
    int programKey = 0;
    PipelineDesc desc;
    /** The fragment stage's bindings (textures in slot order). */
    const void* bindings = nullptr;
    int bindingCount = 0;
  };
  struct Readback {
    GLuint pbo = 0;
    RectI rect;
    TextureFormat format = TextureFormat::Rgba8;
    GLenum readFormat = GL_RGBA;
    GLenum readType = GL_UNSIGNED_BYTE;
    int readBpp = 4;
    FenceValue fence = 0;
  };

  Result<GLuint> Program(ShaderProgram program, const void** bindings, int* bindingCount);

  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLContext context_ = EGL_NO_CONTEXT;
  EGLSurface pbuffer_ = EGL_NO_SURFACE;
  std::string eglExtensions_;
  std::string glExtensions_;
  GpuCaps caps_;

  uint32_t next_ = 0;
  std::map<uint32_t, Tex> textures_;
  std::map<uint32_t, Target> targets_;
  std::map<uint32_t, Pipe> pipelines_;
  std::map<int, GLuint> programs_;
  std::map<uint32_t, Readback> readbacks_;
  std::map<FenceValue, GLsync> fences_;
  FenceValue submitted_ = 0;
  FenceValue completed_ = 0;

  GLuint vao_ = 0;
  GLuint passUbo_ = 0;
  GLuint drawUbo_ = 0;
  GLuint linear_ = 0;
  GLuint nearest_ = 0;
  uint32_t dummies_[5] = {0, 0, 0, 0, 0};
  uint32_t pass_ = 0;
  int passWidth_ = 0;
  int passHeight_ = 0;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif
