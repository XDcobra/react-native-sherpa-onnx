#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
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
  /**
   * The input buffer of a dequeued `slot` and its capacity, to write the
   * sample into directly (then `QueueInputFilled`), or nullptr when the port
   * only takes a copy (`QueueInput`).
   */
  virtual uint8_t* InputBuffer(ssize_t slot, size_t* capacity) {
    (void)slot;
    if (capacity != nullptr) *capacity = 0;
    return nullptr;
  }
  /** Queues `slot` after `size` bytes were written into its `InputBuffer`. */
  virtual bool QueueInputFilled(ssize_t slot, size_t size, int64_t ptsUs,
                                uint32_t flags) {
    (void)slot;
    (void)size;
    (void)ptsUs;
    (void)flags;
    return false;
  }
  /**
   * Callback mode: `fn` runs (any thread, must not block) when a free input
   * slot appears, so the pump needs no poll after feeding. False when the
   * port is polled (the hook is ignored).
   */
  virtual bool SetInputWake(std::function<void()> fn) {
    (void)fn;
    return false;
  }
  virtual OutKind DequeueOutput(int64_t timeoutUs, Output* out) = 0;
  virtual void ReleaseOutput(ssize_t index, bool render, int64_t atNs) = 0;
  virtual void Flush() = 0;
};

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
