#pragma once

#ifdef __ANDROID__

#include "preview/SurfaceHandOver.h"

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <android/native_window.h>

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * Draws RGBA frames onto an ANativeWindow through EGL/GLES2. Unlike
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
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx

#endif
