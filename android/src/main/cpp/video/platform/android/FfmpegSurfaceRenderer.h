#pragma once

#ifdef __ANDROID__

#include "decode/DecoderBackend.h"
#include "preview/Renderers.h"
#include "preview/SurfaceHandOver.h"

#include <android/native_window.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * Preview renderer for streams MediaCodec cannot show (10-bit HEVC, clips
 * below the hardware minimum size): the bundled FFmpeg decoder produces NV12
 * frames, they are converted to RGBA on the CPU and drawn onto the same
 * surface the MediaCodec renderer draws into, through EGL (a CPU lock/post
 * would leave the surface unusable for MediaCodec). Slower than the zero-copy
 * MediaCodec path, so the preview only uses it when MediaCodec cannot.
 */
class FfmpegSurfaceRenderer : public IVideoRenderer {
 public:
  FfmpegSurfaceRenderer();
  ~FfmpegSurfaceRenderer() override;

  void SetWindow(ANativeWindow* window);
  void SetRefreshHz(double hz);

  Status Configure(const VideoTrackInfo& track) override;
  Status Submit(const EncodedPacket& pkt, bool displayFlag,
                uint64_t gen) override;
  bool ReadyForMore() const override;
  void Flush(uint64_t gen) override;
  void SetPrerollUntil(int64_t tUs) override;
  void SignalEos(uint64_t gen) override;
  void Drain(int64_t clockUs, int64_t nowNs, int64_t vsyncNs) override;
  VideoRenderStats stats() const override;
  void Close() override;

 private:
  Status Render(const DecodedRawFrame& frame);
  void PullDecoded();

  ANativeWindow* window_ = nullptr;
  std::unique_ptr<DecoderBackend> decoder_;
  VideoTrackInfo track_;
  uint64_t gen_ = 0;
  bool firstShown_ = false;
  bool eosQueued_ = false;
  bool eosFired_ = false;
  bool failedReported_ = false;
  std::atomic<int64_t> vsyncNs_{16'666'666};
  VideoRenderStats stats_{};
  mutable std::mutex mu_;
  int64_t prerollUntilUs_ = 0;
  std::deque<DecodedRawFrame> ready_;
  std::unordered_map<int64_t, bool> displayByPts_;
  std::vector<uint8_t> rgba_;
  std::vector<uint8_t> rotated_;
  WindowPresenter presenter_;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx

#endif
