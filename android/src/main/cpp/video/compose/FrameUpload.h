#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "compose/GpuDevice.h"
#include "compose/Scene.h"
#include "decode/DecoderBackend.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The upload path of the GPU input (G3): CPU frames (FFmpeg, or a platform
 * decoder's CPU output where the SurfaceTexture path does not fit) become two
 * plane textures, R8 / RG8 for 8-bit, R16 / RG16 for 10-bit, or R16Uint /
 * Rg16Uint where GLES lacks `EXT_texture_norm16` (`SelectPlaneFormats`, probed
 * at device start). 10-bit planes are MSB-aligned 16-bit samples (P010).
 *
 * Plane textures are pooled by size and format: a binding's lease returns its
 * pair to the pool when it is released, which happens once the GPU work that
 * sampled it completed (`InFlightFrames`). Uploads are staged by the backend
 * in command order, so a pair is reused only after that.
 *
 * Not thread-safe; the compositor thread only. The uploader must outlive the
 * leases it handed out.
 */
class FrameUploader {
 public:
  explicit FrameUploader(GpuDevice* device);
  ~FrameUploader();
  FrameUploader(const FrameUploader&) = delete;
  FrameUploader& operator=(const FrameUploader&) = delete;

  /**
   * Uploads `frame` (8-bit NV12, or 16-bit MSB-aligned planes when
   * `frame.bitDepth` > 8) and binds it with `encoding`. The frame's buffer is
   * not kept: the upload copies it into the staging of the command stream.
   */
  Result<FrameBinding> Upload(const DecodedRawFrame& frame, const YuvEncoding& encoding);

  /** Plane pairs currently in the pool / handed out (tests). */
  size_t pooled() const;
  size_t inUse() const;

 private:
  struct Pair {
    uint32_t y = 0;
    uint32_t uv = 0;
    int width = 0;
    int height = 0;
    TextureFormat luma = TextureFormat::R8;
    bool used = false;
  };
  struct State;

  GpuDevice* device_;
  std::shared_ptr<State> state_;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
