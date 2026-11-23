#pragma once

#include <cstdint>
#include <sys/types.h>

namespace sherpa_onnx {
namespace video {

/** How long a decoder may stay without output and without a free input slot. */
constexpr int64_t kEosSlotStallNs = 3'000'000'000LL;

/**
 * Waits for a free input slot to queue the end-of-stream marker.
 *
 * The slots of a reordering decoder free up only as its output is collected,
 * and a slow healthy decoder may need many frame times to do so. The wait
 * therefore lasts while the decoder keeps producing (`progress()` changes) and
 * ends only after `stallNs` without output and without a slot: a decoder that
 * is stuck, not one that is slow. A fixed number of tries failed healthy
 * decodes at the very end of the stream.
 *
 * `collect()` drains the decoder's output, `tryDequeue()` asks for a slot
 * (negative when none), `progress()` is a counter that grows with every output
 * the decoder produced, `nowNs()` is a monotonic clock. Returns the slot, or
 * -1 on a stall.
 */
template <class Collect, class TryDequeue, class Progress, class Now>
ssize_t WaitForEosSlot(Collect collect, TryDequeue tryDequeue,
                       Progress progress, Now nowNs, int64_t stallNs) {
  auto lastProgress = progress();
  int64_t lastChangeNs = nowNs();
  for (;;) {
    collect();
    const ssize_t ix = tryDequeue();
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
