#pragma once

#ifdef __ANDROID__

#include "preview/SurfaceCodecRenderer.h"

#include <android/native_window.h>

#include <string>

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * Preview renderer over an `AMediaCodec` decoder that renders to a surface.
 * The feed, hold and watchdog logic lives in SurfaceCodecRenderer.
 */
class MediaCodecSurfaceRenderer : public SurfaceCodecRenderer {
 public:
  MediaCodecSurfaceRenderer();
  ~MediaCodecSurfaceRenderer() override;

  void SetWindow(ANativeWindow* window);
  void SetRefreshHz(double hz);
  void SetAllowedCodecName(std::string name) { allowedName_ = std::move(name); }
  int64_t vsyncNs() const { return vsyncNs_.load(); }

 private:
  ANativeWindow* window_ = nullptr;
  std::string allowedName_;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx

#endif
