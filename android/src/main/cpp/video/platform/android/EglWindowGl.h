#pragma once

#ifdef __ANDROID__

#include "preview/SurfaceHandOver.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/native_window.h>

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * Draws RGBA frames onto an ANativeWindow through EGL with an OpenGL ES 3.0
 * context (the compositor's API level), or ES 2.0 where the driver has no ES 3
 * config, so this platform preview path keeps working there. Unlike
 * ANativeWindow_lock, an EGL window surface disconnects its producer when it
 * is destroyed, so MediaCodec can configure on the same window afterwards.
 *
 * The context is bound only inside Open/Draw/Close, so Close may run on any
 * thread. The shared EGL display is never terminated.
 */
class EglWindowGl : public IWindowGl {
 public:
  EglWindowGl() = default;
  ~EglWindowGl() override { Close(); }

  Status Open(void* window) override;
  Status Draw(const uint8_t* rgba, int w, int h, bool mirror) override;
  void Close() override;
  bool isOpen() const override { return surface_ != EGL_NO_SURFACE; }
  /** Client version of the open context: 3, or 2 on the fallback; 0 when closed. */
  int clientVersion() const { return clientVersion_; }

 private:
  Status BuildPipeline();

  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLContext context_ = EGL_NO_CONTEXT;
  EGLSurface surface_ = EGL_NO_SURFACE;
  GLuint program_ = 0;
  GLuint texture_ = 0;
  GLint mirrorLoc_ = -1;
  int texW_ = 0;
  int texH_ = 0;
  int clientVersion_ = 0;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx

#endif
