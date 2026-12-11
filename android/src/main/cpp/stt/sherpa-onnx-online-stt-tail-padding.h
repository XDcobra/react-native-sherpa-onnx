/**
 * sherpa-onnx-online-stt-tail-padding.h
 *
 * Zero padding that a streaming STT session appends at the end of the audio,
 * before InputFinished. Shared by the Android and iOS pipeline workers.
 *
 * The online recognizer decodes only while processed + T < frames ready (T = the
 * chunk size of the encoder, read from its metadata), and InputFinished does not
 * pad. Without padding an input of fewer than T + 1 frames never reaches the
 * encoder and a longer one loses its last partial chunk. Upstream tools pad too
 * (sherpa-onnx.cc: 0.8 s).
 */
#ifndef SHERPA_ONNX_ONLINE_STT_TAIL_PADDING_H
#define SHERPA_ONNX_ONLINE_STT_TAIL_PADDING_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sherpaonnx {

/** Upstream default tail padding (seconds); also the floor. */
constexpr double kOnlineSttMinTailPaddingSeconds = 0.8;
/** Feature frame shift of the online recognizer front end (seconds). */
constexpr double kOnlineSttFrameShiftSeconds = 0.01;

/**
 * Samples of tail padding: max(0.8 s, (T + 2) frames). `encoderChunkFrames` is T
 * from the encoder metadata; 0 (or less) when the family has none, which gives 0.8 s.
 */
inline size_t OnlineSttTailPadSamples(int32_t sampleRate, int32_t encoderChunkFrames) {
  if (sampleRate <= 0) return 0;
  const double minSamples = kOnlineSttMinTailPaddingSeconds * sampleRate;
  const double chunkSamples =
      encoderChunkFrames > 0
          ? (static_cast<double>(encoderChunkFrames) + 2.0) * kOnlineSttFrameShiftSeconds * sampleRate
          : 0.0;
  return static_cast<size_t>(std::max(minSamples, chunkSamples) + 0.5);
}

/**
 * Clamps token timestamps (microseconds) to the end of the real input: the tail padding is
 * silence, so a token the recognizer places inside it ends at the input end. Token timestamps
 * are relative to the current segment, which starts at `segmentStartUs` on the session clock
 * (-1 when unknown, treated as 0); the limit is therefore inputEnd - segmentStart.
 * `samplesRead` counts the real input only (not the padding).
 */
inline void ClampTimestampsToInputEnd(std::vector<int64_t>& timestampsUs, int64_t samplesRead,
                                      int32_t sampleRate, int64_t segmentStartUs = -1) {
  if (sampleRate <= 0) return;
  const int64_t inputEndUs = samplesRead * 1000000LL / sampleRate;
  const int64_t limitUs = std::max<int64_t>(0, inputEndUs - std::max<int64_t>(0, segmentStartUs));
  for (auto& ts : timestampsUs) {
    if (ts > limitUs) ts = limitUs;
  }
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ONLINE_STT_TAIL_PADDING_H
