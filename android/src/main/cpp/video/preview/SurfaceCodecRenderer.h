#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "VideoTypes.h"
#include "preview/DisplayDecoderChoice.h"
#include "preview/FrameScheduler.h"
#include "preview/Renderers.h"
#include "preview/SurfaceCodecPort.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * Preview renderer over a surface-bound hardware decoder (`SurfaceCodecPort`).
 * Feeds packets while the decoder takes them, holds one decoded frame until
 * its presentation time, and reports a decoder that never emits.
 *
 * Input is bounded by the decoder's own input slots, not by a count here: a
 * decoder behind a B-frame stream emits its first frame only after it has
 * been given several packets, and stopping earlier starves it.
 */
class SurfaceCodecRenderer : public IVideoRenderer {
 public:
  using PortFactory = std::function<std::unique_ptr<SurfaceCodecPort>(
      const VideoTrackInfo& track, Status* status)>;

  SurfaceCodecRenderer();
  ~SurfaceCodecRenderer() override;

  void SetPortFactory(PortFactory f) { makePort_ = std::move(f); }
  /** Monotonic clock for the silence watchdog; tests replace it. */
  void SetClock(std::function<int64_t()> now) { now_ = std::move(now); }

  Status Configure(const VideoTrackInfo& track) override;
  Status Submit(const EncodedPacket& pkt, bool displayFlag,
                uint64_t gen) override;
  bool ReadyForMore() const override;
  void Flush(uint64_t gen) override;
  void SetPrerollUntil(int64_t tUs) override;
  void SetPumpWake(std::function<void()> fn) override;
  bool WakesPumpOnInput() const override;
  void SignalEos(uint64_t gen) override;
  void Drain(int64_t clockUs, int64_t nowNs, int64_t vsyncNs) override;
  VideoRenderStats stats() const override;
  void Close() override;

  /** Packets accepted since the codec started (diagnostics, tests). */

 protected:
  Status EnsurePort();
  void ClosePortLocked();

  mutable std::mutex mu_;
  std::atomic<int64_t> vsyncNs_{16'666'666};

 private:
  bool TryQueueEosLocked();

  PortFactory makePort_;
  std::function<void()> pumpWake_;
  bool portWakes_ = false;
  std::function<int64_t()> now_;
  std::unique_ptr<SurfaceCodecPort> port_;
  VideoTrackInfo track_;
  uint64_t gen_ = 0;
  bool firstShown_ = false;
  bool eosWanted_ = false;
  bool eosQueued_ = false;
  bool queuedSinceStart_ = false;
  VideoRenderStats stats_{};
  ssize_t heldOutput_ = -1;
  int64_t heldPtsUs_ = 0;
  bool heldDisplay_ = true;
  int64_t prerollUntilUs_ = 0;
  std::unordered_map<int64_t, bool> displayByPts_;
  int64_t inputsSinceOutput_ = 0;
  int64_t firstInputNs_ = 0;
  bool loggedFirstOutput_ = false;
  // A decoder that takes packets and never emits a frame is reported through
  // onFailed (VIDEO_CODEC_UNSUPPORTED) so the preview can switch decoder.
  SilenceWatchdog watchdog_;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
