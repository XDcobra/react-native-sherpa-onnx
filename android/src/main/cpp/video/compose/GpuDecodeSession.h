#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "compose/Scene.h"
#include "core/PacketSource.h"
#include "core/Timeline.h"
#include "decode/DecoderBackend.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The decoder's session is gone (VideoToolbox invalidates it while the app is
 * in the background: `kVTInvalidSessionErr`, the code "invalid-session"). The
 * decoder is not broken: a new instance decodes the stream again from a
 * keyframe. Preview: the compositor opens it again and the picture restarts
 * at the position; export: the attempt starts over (`VIDEO_EXPORT_RESTART`).
 */
inline bool IsDecoderSessionLost(const Status& st) { return st.errorCode == "invalid-session"; }

/**
 * Turns one decoded frame into what the renderer binds (G3): imports a
 * platform image (`GpuDevice::ImportExternal`: a SurfaceTexture latch, the
 * planes of a `CVPixelBuffer`) or uploads CPU planes. The returned binding's
 * `lease` owns the decoder buffer and the textures; the caller keeps it in
 * `InFlightFrames` until the GPU work that samples it completed. Runs on the
 * compositor thread. `kErrTryAgain` when the previous frame of a one-image
 * source (a SurfaceTexture) is still held; the binder then leaves `frame`
 * untouched and the session keeps it for the next `Acquire`.
 */
using FrameBinder = std::function<Result<FrameBinding>(DecodedRawFrame&& frame)>;

/**
 * The decode session of the GPU input path: frames are leased from it as
 * `FrameBinding`s, never copied into the CPU frame cache (which serves only
 * the CPU path: ML inputs, background work).
 *
 * Reads are mostly forward (export pieces, playback) with jumps (segments,
 * seeks). The session feeds packets from the keyframe of the target only until
 * the target is out, keeps frames the decoder emitted beyond it (unbound, in
 * the decoder's own buffers) for the next reads, and drops frames behind the
 * target. Decoder output order is not assumed (VideoToolbox
 * emits B-frame streams in decode order). Nothing is cached across a seek.
 */
class GpuDecodeSession {
 public:
  struct Options {
    /** Bound on waiting for the decoder: tries x 20 ms. */
    int maxWaits = 150;
    /**
     * True when the caller gave up (a cancelled export, a stopped decode-ahead):
     * `Acquire` then returns `VIDEO_CANCELLED` at its next step (every wait on
     * the decoder is one 20 ms slice) instead of after `maxWaits`.
     */
    std::function<bool()> cancelled;
  };

  GpuDecodeSession(PacketSource* source, const Timeline* timeline,
                   std::shared_ptr<DecoderBackend> decoder, FrameBinder binder);
  GpuDecodeSession(PacketSource* source, const Timeline* timeline,
                   std::shared_ptr<DecoderBackend> decoder, FrameBinder binder, Options options);
  ~GpuDecodeSession();

  /** Configures the decoder for the source's track (once). */
  Status Open();
  /**
   * The decoder was configured for the track already (a codec selector
   * configures each candidate it tries): `Open` does not configure it again.
   */
  void MarkConfigured() { opened_ = true; }

  /** The frame at presentation index `pres`, bound for the renderer. */
  Result<FrameBinding> Acquire(int64_t pres);
  /**
   * True when `Acquire(pres)` would seek (flush the decoder). A flush takes
   * back every output buffer the decoder handed out, so frames decoded before
   * it and still unbound elsewhere (a decode-ahead queue) become stale.
   */
  bool NeedsSeek(int64_t pres) const;

  /** Seeks (flush + keyframe) so far. */
  int seeks() const { return seeks_; }
  /** Frames decoded and dropped without being bound (behind the target). */
  int64_t dropped() const { return dropped_; }
  int64_t decoded() const { return decoded_; }
  /** Frames held ahead, unbound. */
  size_t ahead() const { return ahead_.size(); }

 private:
  bool Cancelled() const { return options_.cancelled && options_.cancelled(); }
  Status Seek(int64_t pres);
  /** Collects decoder output; frames behind `target` are dropped. */
  void Collect(int64_t target);
  bool Take(int64_t pres, DecodedRawFrame* out);
  int64_t PresentationOf(const DecodedRawFrame& f) const;

  PacketSource* source_;
  const Timeline* timeline_;
  std::shared_ptr<DecoderBackend> decoder_;
  FrameBinder binder_;
  Options options_;
  bool opened_ = false;
  bool started_ = false;
  bool ended_ = false;
  int64_t lastSubmitted_ = -1;  // decode index
  int64_t lastAcquired_ = -1;   // presentation index
  int64_t keyPres_ = -1;        // keyframe the current run started at
  std::map<int64_t, DecodedRawFrame> ahead_;
  int seeks_ = 0;
  int64_t dropped_ = 0;
  int64_t decoded_ = 0;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
