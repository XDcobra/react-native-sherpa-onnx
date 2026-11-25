#pragma once

#include <cstddef>
#include <cstdint>
#include <sys/types.h>

namespace sherpa_onnx {
namespace video {
namespace preview {

/** Buffer flags of the port; the values match the NDK MediaCodec flags. */
constexpr uint32_t kPortKeyFrame = 1;
constexpr uint32_t kPortEndOfStream = 4;

/**
 * The slice of a surface-bound hardware decoder the preview renderer drives:
 * input slots, output buffers that are released to a surface at a time, and
 * flush. The Android implementation wraps `AMediaCodec`; host tests supply a
 * fake decoder that withholds output the way a reordering decoder does.
 */
class SurfaceCodecPort {
 public:
  enum class OutKind { Buffer, TryAgain, FormatChanged };
  struct Output {
    ssize_t index = -1;
    int64_t ptsUs = 0;
    uint32_t flags = 0;
  };

  virtual ~SurfaceCodecPort() = default;
  virtual const char* name() const = 0;
  /** A free input slot, or < 0 when none frees up within `timeoutUs`. */
  virtual ssize_t DequeueInput(int64_t timeoutUs) = 0;
  virtual size_t InputCapacity(ssize_t slot) = 0;
  /** Copies `data` into `slot` and queues it. False when it does not fit. */
  virtual bool QueueInput(ssize_t slot, const uint8_t* data, size_t size,
                          int64_t ptsUs, uint32_t flags) = 0;
  /** Gives a dequeued `slot` back unused (queued empty, size 0, no flags), for
   *  a packet that was not queued. Without it the decoder loses the slot. */
  virtual void ReturnInput(ssize_t slot) {
    QueueInput(slot, nullptr, 0, 0, 0);
  }
  virtual OutKind DequeueOutput(int64_t timeoutUs, Output* out) = 0;
  virtual void ReleaseOutput(ssize_t index, bool render, int64_t atNs) = 0;
  virtual void Flush() = 0;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
