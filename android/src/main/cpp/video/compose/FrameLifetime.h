#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>

#include "compose/GpuDevice.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Frame lifetime on the GPU path (G3 leases decoder frames through this).
 *
 * A decoded frame is leased from its decode session (a `VideoFrameLease`, a
 * retained `CVPixelBuffer`, a latched SurfaceTexture). The renderer imports it
 * (`GpuDevice::ImportExternal`, or uploads its planes), binds it to the draws
 * that show it (`FrameBinding`), submits, and hands the lease here together
 * with the submission's fence. The lease, and the imported texture, are
 * released only when that fence has completed, never while the GPU may still
 * sample the buffer. With N frames in flight the decode session needs N
 * buffers beyond its own look-ahead, so sessions on this path size their pool
 * for it. A SurfaceTexture holds one image at a time: its lease completes the
 * latch, and the next frame is rendered only after `Collect` released it.
 */
class InFlightFrames {
 public:
  /** Keeps `lease` (and `texture`, released through the device) until `fence`. */
  void Hold(FenceValue fence, std::shared_ptr<void> lease, uint32_t texture = 0) {
    entries_.push_back({fence, std::move(lease), texture});
  }

  /** Releases everything whose fence completed, oldest first; returns how many. */
  size_t Collect(GpuDevice& device) {
    size_t released = 0;
    while (!entries_.empty() && device.IsComplete(entries_.front().fence)) {
      Release(device, &entries_.front());
      entries_.pop_front();
      ++released;
    }
    return released;
  }

  /** Waits for the newest fence, then releases everything (end of a job). */
  Status Drain(GpuDevice& device, int64_t timeoutUs) {
    if (!entries_.empty()) {
      auto st = device.Wait(entries_.back().fence, timeoutUs);
      if (!st.ok) {
        return st;
      }
    }
    while (!entries_.empty()) {
      Release(device, &entries_.front());
      entries_.pop_front();
    }
    return Status::Ok();
  }

  size_t held() const { return entries_.size(); }

 private:
  struct Entry {
    FenceValue fence = 0;
    std::shared_ptr<void> lease;
    uint32_t texture = 0;
  };

  static void Release(GpuDevice& device, Entry* e) {
    if (e->texture != 0) {
      device.ReleaseTexture(e->texture);
    }
    e->lease.reset();
  }

  /** Fences increase, so the queue is in completion order. */
  std::deque<Entry> entries_;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
