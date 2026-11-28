#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

class VideoEntry;

struct AudioExtractOptions {
  int64_t rangeStartUs = 0;
  int64_t rangeEndUs = -1;  // < 0 → audio track end
  int targetSampleRate = 16000;  // 0 → keep source rate
  /**
   * 1: mono (channels averaged). 2: two channels interleaved (a mono track is
   * duplicated, more than two are downmixed by the decoder).
   */
  int channels = 1;
  /**
   * When set, converted frames go here (interleaved, `channels` per frame)
   * instead of a file: nothing is spooled and `outPath` is ignored. Returning
   * false stops the extraction with `kErrCancelled`.
   */
  std::function<bool(const float* frames, int count)> sink;
};

struct AudioExtractResult {
  /** Frames written (samples per channel). */
  int64_t numSamples = 0;
  int channels = 1;
  int sampleRate = 0;
  int64_t mediaStartUs = 0;
  std::string sourceCodec;
  int sourceSampleRate = 0;
  int sourceChannels = 0;
  std::string path;
  /**
   * Set when the run failed only because the range holds no audio samples
   * (not because a decoder or the resampler failed): the failure is
   * `VIDEO_AUDIO_DECODE_FAILED` for the caller of `extractAudio`, and silence
   * for a mix.
   */
  bool noSamplesInRange = false;
};

class VideoAudioExtractor {
 public:
  using ProgressFn = std::function<void(int percent, int64_t decodedUs)>;

  static Status Run(std::shared_ptr<VideoEntry> entry,
                    const AudioExtractOptions& opts, const std::string& outPath,
                    std::atomic<bool>* cancel, ProgressFn progress,
                    AudioExtractResult* out);
};

}  // namespace video
}  // namespace sherpa_onnx
