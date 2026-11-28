#pragma once

#ifdef __ANDROID__

#include <GLES3/gl3.h>
#include <android/native_window.h>
#include <jni.h>

#include <cstdint>
#include <memory>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

/**
 * Resolves `com.sherpaonnx.video.gpu.DecoderSurfaceTexture` (G3). Call once
 * from a Java-initiated JNI call: only such a thread sees the app's class
 * loader, a native thread that attaches later would not find the class.
 */
bool InitSurfaceTextureBridge(JNIEnv* env);
bool SurfaceTextureBridgeReady();

/** How a latched frame is read: through Java, or the NDK `ASurfaceTexture` (API 28+). */
enum class LatchPath { Java, Ndk };
const char* LatchPathName(LatchPath path);

/**
 * One decoder's SurfaceTexture: a Java `SurfaceTexture` on a GL external
 * texture, its `ANativeWindow` for `AMediaCodec_configure`, and a looper of its
 * own for `onFrameAvailable`. One buffer at a time: the decoder renders, then
 * `Latch` waits for that buffer and makes it the texture's image
 * (`updateTexImage`), which also releases the previous one.
 *
 * Create, latch and destroy it on the GL thread with the context current
 * (the context the texture belongs to).
 */
class SurfaceTextureSink {
 public:
  /** `oesTexture`: a GL_TEXTURE_EXTERNAL_OES name of the current context. */
  static Result<std::unique_ptr<SurfaceTextureSink>> Create(GLuint oesTexture);
  ~SurfaceTextureSink();
  SurfaceTextureSink(const SurfaceTextureSink&) = delete;
  SurfaceTextureSink& operator=(const SurfaceTextureSink&) = delete;

  ANativeWindow* window() const { return window_; }

  /**
   * Waits up to `timeoutUs` for the buffer the decoder rendered and latches
   * it. Gives its timestamp (ns; the decoder's pts x 1000) and the transform
   * matrix (column-major). `VIDEO_TRY_AGAIN` on timeout.
   */
  Status Latch(int64_t timeoutUs, int64_t* timestampNs, float transform[16]);

  /** Buffers that arrived and were not latched (0 when in step). */
  int64_t Pending();

  /** True where `ASurfaceTexture` exists (API 28+). */
  bool ndkAvailable() const { return ndk_ != nullptr; }
  void SetLatchPath(LatchPath path);
  LatchPath latchPath() const { return path_; }

 private:
  SurfaceTextureSink() = default;

  jobject object_ = nullptr;  // global ref to DecoderSurfaceTexture
  jobject texture_ = nullptr;  // global ref to its SurfaceTexture
  ANativeWindow* window_ = nullptr;
  void* ndk_ = nullptr;  // ASurfaceTexture*
  LatchPath path_ = LatchPath::Java;
};

}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
