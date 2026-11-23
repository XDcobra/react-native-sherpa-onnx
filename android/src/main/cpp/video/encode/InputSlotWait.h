#pragma once

#include <cstdint>
#include <sys/types.h>

namespace sherpa_onnx {
namespace video {

/** How long an encoder may stay without output and without a free input buffer. */
constexpr int64_t kEncoderInputStallNs = 3'000'000'000LL;

/**
 * Gets a free input buffer of a byte-buffer encoder.
 *
 * A busy encoder is normal: it fills its input queue while its output is not
 * collected, and a software encoder may need many frame times per frame. The
 * first try is a single short wait (the normal path). When it fails, the wait
 * continues while the encoder keeps producing output (`progress()` changes)
 * and ends only after `stallNs` without output and without a buffer: an
 * encoder that is stuck, not one that is slow.
 *
 * `tryDequeue()` blocks for a short time and returns the buffer index or a
 * negative value. `collect()` drains the encoder's output and returns false on
 * a hard error (the wait stops, -2 is returned). `progress()` is a counter
 * that grows with every output buffer the encoder produced, `nowNs()` is a
 * monotonic clock. Returns the index, -1 on a stall, -2 on a `collect` error.
 */
template <class TryDequeue, class Collect, class Progress, class Now>
ssize_t AcquireEncoderInputSlot(TryDequeue tryDequeue, Collect collect,
                                Progress progress, Now nowNs,
                                int64_t stallNs) {
  ssize_t ix = tryDequeue();
  if (ix >= 0) return ix;
  auto lastProgress = progress();
  int64_t lastChangeNs = nowNs();
  for (;;) {
    if (!collect()) return -2;
    ix = tryDequeue();
    if (ix >= 0) return ix;
    const auto now = progress();
    const int64_t t = nowNs();
    if (now != lastProgress) {
      lastProgress = now;
      lastChangeNs = t;
    } else if (t - lastChangeNs >= stallNs) {
      return -1;
    }
  }
}

}  // namespace video
}  // namespace sherpa_onnx
