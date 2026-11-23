#pragma once

#include <cstdint>
#include <set>
#include <string>

#include "VideoTypes.h"
#include "codec/CodecPolicy.h"
#include "codec/CodecTypes.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * The decoder request of a preview. It describes the stream like the decode
 * request of the buffer does (codec, size, fps, bit depth), so the planner
 * skips an 8-bit platform decoder for a 10-bit stream.
 */
sherpa_onnx::codec::Request MakeDisplayRequest(
    const VideoTrackInfo& track, sherpa_onnx::codec::Policy policy,
    const std::string& ownerKey);

/**
 * Which decoder a preview switches to when the chosen one cannot show the
 * stream. One switch per preview: a decoder that failed is never retried and
 * software is the end of the line.
 */
class DisplayFallback {
 public:
  /**
   * The step to try after `failed` stopped producing frames, or nullptr. Only
   * a software step qualifies (FFmpeg first, as the plan orders them), and
   * only the first call per preview returns one.
   */
  const sherpa_onnx::codec::Provider* Next(
      const sherpa_onnx::codec::Plan& plan, const std::string& failed);

  bool used() const { return used_; }
  void MarkTried(const std::string& provider) { tried_.insert(provider); }

 private:
  bool used_ = false;
  std::set<std::string> tried_;
};

/**
 * Detects a decoder that takes packets and never emits a frame (Google's
 * `OMX.google.h264.decoder` on a 16x32 clip). Armed when the first packet is
 * queued, satisfied by the first output.
 *
 * A healthy decoder behind a B-frame stream is silent for a while too: it
 * emits only after several packets (the reorder depth). Silence therefore
 * counts only once the decoder was given a fair chance: `kMinInputs` packets
 * went in, or it stopped taking input (all its slots are full), or the
 * stream ended. Without that, a slow feed of a deep reorder would trip it.
 */
class SilenceWatchdog {
 public:
  static constexpr int64_t kDefaultTimeoutNs = 2'000'000'000LL;
  static constexpr int kMinInputs = 32;

  explicit SilenceWatchdog(int64_t timeoutNs = kDefaultTimeoutNs)
      : timeoutNs_(timeoutNs) {}

  void OnInput(int64_t nowNs) {
    refused_ = false;
    if (gotOutput_) return;
    if (!armed_) {
      armed_ = true;
      sinceNs_ = nowNs;
      inputs_ = 0;
    }
    ++inputs_;
  }
  /** The decoder had no free input slot for the packet on offer. */
  void OnInputRefused() { refused_ = true; }
  /** The end of the stream was queued: no more input will come. */
  void OnNoMoreInput() { ended_ = true; }
  void OnOutput() {
    gotOutput_ = true;
    armed_ = false;
  }
  /** Pending input is gone (flush): wait for new input before counting. */
  void OnFlush() {
    armed_ = false;
    refused_ = false;
    ended_ = false;
    inputs_ = 0;
  }
  /** True once, when input waited `timeoutNs` without any output. */
  bool Silent(int64_t nowNs) {
    if (!armed_ || gotOutput_ || reported_) return false;
    if (nowNs - sinceNs_ < timeoutNs_) return false;
    if (inputs_ < kMinInputs && !refused_ && !ended_) return false;
    reported_ = true;
    return true;
  }
  void Reset() { *this = SilenceWatchdog(timeoutNs_); }

 private:
  int64_t timeoutNs_;
  bool armed_ = false;
  bool gotOutput_ = false;
  bool reported_ = false;
  bool refused_ = false;
  bool ended_ = false;
  int inputs_ = 0;
  int64_t sinceNs_ = 0;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
