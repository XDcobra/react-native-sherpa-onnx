#ifndef SHERPA_ONNX_SPEAKER_EMBEDDING_CANCEL_H
#define SHERPA_ONNX_SPEAKER_EMBEDDING_CANCEL_H

// Chunked feed of speaker-embedding extraction. Header-only and free of the
// sherpa-onnx C API so host tests can cover it. The operation's cancel flag
// comes from the one cancel registry (common/SoCancel.h).

#include <algorithm>
#include <cstdint>

#include "SoCancel.h"

namespace sherpaonnx::speaker_embedding {

/** One operation's cancel flag, checked at the checkpoints of a compute (common/SoCancel.h). */
using CancelToken = sherpaonnx::cancel::CancelToken;

/**
 * Feeds `[start, end)` to `feed(offset, count)` in chunks of at most
 * `chunk` samples, checking `cancel` before each chunk. Returns false when
 * it stopped because of the cancel. The model run itself is not interruptible;
 * feature extraction happens while the waveform is fed, so chunking is where
 * a long input can stop early.
 */
template <typename Feed>
bool FeedInChunks(int32_t start, int32_t end, int32_t chunk,
                  const CancelToken* cancel, Feed&& feed) {
  if (chunk <= 0) chunk = end - start;
  for (int32_t pos = start; pos < end;) {
    if (cancel != nullptr && cancel->IsCancelled()) return false;
    const int32_t n = std::min(chunk, end - pos);
    feed(pos, n);
    pos += n;
  }
  return true;
}

}  // namespace sherpaonnx::speaker_embedding

#endif  // SHERPA_ONNX_SPEAKER_EMBEDDING_CANCEL_H
