#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "compose/FrameLifetime.h"
#include "compose/Renderer.h"
#include "compose/Scene.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Stills and thumbnails (G4): a scene rendered at the size it is shown at (the
 * scene's canvas is the target size, so nothing is scaled on the CPU) and read
 * back asynchronously. `Request` records the render and the readback and
 * submits; it never waits. `Read` answers `VIDEO_TRY_AGAIN` until the GPU has
 * finished, so a timeline strip can keep several in flight and collect them as
 * they complete. The pixels are the canvas (RGBA8, premultiplied by an opaque
 * background, row 0 at the top); an RGBA16F canvas is read back as half floats.
 */
class StillReadback {
 public:
  explicit StillReadback(Renderer* renderer);
  ~StillReadback();
  StillReadback(const StillReadback&) = delete;
  StillReadback& operator=(const StillReadback&) = delete;

  /** Returns a ticket. `leases` stay alive until the GPU read their frames. */
  Result<uint32_t> Request(const Scene& scene, const FrameLookup& frames,
                           std::vector<std::shared_ptr<void>> leases,
                           TextureFormat format = TextureFormat::Rgba8);
  /** True once the still behind `ticket` can be read without waiting. */
  bool Ready(uint32_t ticket);
  /** Copies the still (rows of `stride` bytes) and frees the ticket; TRY_AGAIN while in flight. */
  Status Read(uint32_t ticket, void* dst, size_t stride);
  /**
   * `Read`, waiting up to `timeoutMs` for the GPU (polling every `pollUs`).
   * A GPU that does not finish in time fails with `VIDEO_GPU_UNAVAILABLE`
   * (the still stays requested; it is released with the object), never with
   * the internal `VIDEO_TRY_AGAIN`.
   */
  Status ReadWait(uint32_t ticket, void* dst, size_t stride, double timeoutMs,
                  int pollUs = 500);
  /** Stills requested and not read yet. */
  size_t pending() const { return tickets_.size(); }

 private:
  struct Ticket {
    TargetTexture target;
    uint32_t readback = 0;
    FenceValue fence = 0;
  };
  Renderer* renderer_;
  InFlightFrames held_;
  std::map<uint32_t, Ticket> tickets_;
  uint32_t next_ = 0;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
