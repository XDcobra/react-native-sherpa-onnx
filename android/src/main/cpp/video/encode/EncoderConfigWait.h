#pragma once

#include <cstddef>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

/**
 * The bounded wait for an encoder's parameter sets (H.264 / HEVC need them
 * before the muxer header). An encoder hands them over when it likes: with the
 * first buffer, once its pipeline is full, or only after end of stream when
 * the clip is shorter than that. With Surface input the codec consumes frames
 * asynchronously, so the config comes a few presented frames later (G0: 2-8
 * frames; 1-3-frame clips only after end of input). Packets are held back
 * until the header can be written, and the wait is bounded so that a broken
 * encoder does not buffer the whole clip in memory.
 *
 * This is the rule `VideoExportSession` applies inline today (same limits);
 * the GPU export (G5) uses this one and deletes the inline copy.
 */
struct ConfigWaitLimits {
  int maxFrames = 60;
  size_t maxBytes = 32u * 1024u * 1024u;
};

/**
 * Puts frames into the encoder until `hasConfig()`, at most `limits` of them.
 * `next(&pending, &done)` puts one more frame in (encode, or render and
 * present) and appends what came out; it sets `done` when there are no more
 * frames. When every frame is in and there is still no config, `flush(&pending)`
 * ends the stream, which makes such an encoder release its config and the
 * frames it holds; `*flushed` is then true and the stream is over.
 * `*framesDone` tells the caller whether frames are left for its main loop.
 */
template <class HasConfig, class Next, class Flush>
Status PrimeEncoderConfig(HasConfig hasConfig, Next next, Flush flush,
                          std::vector<EncodedPacket>* pending, bool* framesDone, bool* flushed,
                          int* primed, const ConfigWaitLimits& limits = {}) {
  *flushed = false;
  *primed = 0;
  size_t pendingBytes = 0;
  while (!hasConfig() && !*framesDone) {
    if (*primed >= limits.maxFrames || pendingBytes > limits.maxBytes) {
      return Status::Fail(kErrEncodeFailed, "encoder produced no config");
    }
    Status st = next(pending, framesDone);
    if (!st.ok) {
      return st;
    }
    if (*framesDone) {
      break;
    }
    ++*primed;
    pendingBytes = 0;
    for (const auto& p : *pending) {
      pendingBytes += p.payload.size();
    }
  }
  if (!hasConfig()) {
    Status st = flush(pending);
    *flushed = true;
    if (!st.ok) {
      return st;
    }
    if (!hasConfig()) {
      return Status::Fail(kErrEncodeFailed, "encoder produced no config");
    }
  }
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx
