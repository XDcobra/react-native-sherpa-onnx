#pragma once

#include <cstdint>

#include "encode/InputSlotWait.h"

namespace sherpa_onnx {
namespace video {

/** What one poll of an encoder's output queue found. */
enum class EncoderPoll {
  Idle,      // nothing came within the poll time
  Progress,  // an output buffer (or a format / buffer change) was handled
  Eos,       // the end-of-stream buffer was handled
  Error,     // the encoder reported a hard error
};

enum class EosDrain { Done, Stalled, Error };

/**
 * Collects the encoder's output after end of stream was queued, until the
 * end-of-stream buffer arrives.
 *
 * A software encoder may need many frame times for its last frames (a long
 * GOP, a large picture), so the wait is not a number of tries. It lasts while
 * the encoder keeps producing (`Progress`) and ends only after `stallNs`
 * without output and without end of stream: an encoder that is stuck, not one
 * that is slow. A capped loop returned success with the last frames missing.
 *
 * `poll()` waits a short time for one output and returns an EncoderPoll,
 * `nowNs()` is a monotonic clock.
 */
template <class Poll, class Now>
EosDrain DrainUntilEos(Poll poll, Now nowNs, int64_t stallNs) {
  int64_t lastChangeNs = nowNs();
  for (;;) {
    switch (poll()) {
      case EncoderPoll::Eos:
        return EosDrain::Done;
      case EncoderPoll::Error:
        return EosDrain::Error;
      case EncoderPoll::Progress:
        lastChangeNs = nowNs();
        break;
      case EncoderPoll::Idle:
        if (nowNs() - lastChangeNs >= stallNs) return EosDrain::Stalled;
        break;
    }
  }
}

}  // namespace video
}  // namespace sherpa_onnx
