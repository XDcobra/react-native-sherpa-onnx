/**
 * StreamingChunkSize.h
 *
 * Samples one pipeline worker drains per step, one rule for every streaming feature and both
 * bridges. The request crosses as a raw double (never narrowed to an int first), and
 * ResolveStreamingChunkSize applies, in this order:
 * - not finite, or not a whole number (1.5)      -> rejected;
 * - 0 or less (0 is how an unset value arrives)  -> the feature default;
 * - above 30 seconds of audio at the feature's sample rate (a bigger buffer is never useful and
 *   would only allocate memory)                  -> rejected;
 * - otherwise the value.
 * A rejection is the feature's invalid-argument error, with StreamingChunkSizeMessage as text.
 * Header-only.
 */

#ifndef SHERPA_ONNX_STREAMING_CHUNK_SIZE_H
#define SHERPA_ONNX_STREAMING_CHUNK_SIZE_H

#include <cmath>
#include <cstdint>
#include <string>

namespace sherpaonnx {

/** The longest chunk, in seconds of audio. */
constexpr int32_t kStreamingChunkMaxSeconds = 30;

/** Most samples a chunk may hold at `sampleRate` (a rate that is not positive counts as 16 kHz). */
inline int32_t StreamingChunkSizeLimit(int32_t sampleRate) {
  const int64_t rate = sampleRate > 0 ? sampleRate : 16000;
  const int64_t limit = rate * kStreamingChunkMaxSeconds;
  return limit > INT32_MAX ? INT32_MAX : static_cast<int32_t>(limit);
}

/** The text of a rejected chunk size. */
inline std::string StreamingChunkSizeMessage(int32_t sampleRate) {
  return "chunkSize must be a whole number of samples from 1 to " +
         std::to_string(StreamingChunkSizeLimit(sampleRate)) + " (" +
         std::to_string(kStreamingChunkMaxSeconds) + " s of audio); 0 or less selects the default";
}

/**
 * True with `*out` set to the chunk size to use; false when the request is rejected (see the
 * rules above).
 */
inline bool ResolveStreamingChunkSize(double requested, int32_t featureDefault, int32_t sampleRate,
                                      int32_t* out) {
  if (!std::isfinite(requested) || requested != std::trunc(requested)) return false;
  if (requested <= 0.0) {
    *out = featureDefault;
    return true;
  }
  if (requested > static_cast<double>(StreamingChunkSizeLimit(sampleRate))) return false;
  *out = static_cast<int32_t>(requested);
  return true;
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_STREAMING_CHUNK_SIZE_H
