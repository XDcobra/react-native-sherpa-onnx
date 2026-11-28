#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "PaResample.h"
#include "VideoTypes.h"
#include "audio/VideoAudioExtractor.h"
#include "mix/MixPlan.h"

struct PaOfflineEntry;
struct PaMmapRegion;

namespace sherpa_onnx {
namespace video {
namespace mix {

/**
 * Interleaved float PCM of one source at the mix rate, in native memory (an
 * AudioBuffer read in place, a memory-mapped spool file or RAM). Immutable
 * once built, so the render thread reads it without locks.
 */
struct SourceData {
  SourceData();
  ~SourceData();
  SourceData(const SourceData&) = delete;
  SourceData& operator=(const SourceData&) = delete;

  int sampleRate = 0;
  /** 1 or 2. */
  int channels = 1;
  int64_t frames = 0;
  const float* data = nullptr;
  /** Source time (µs) of frame 0: a video range starts where it was cut. */
  int64_t originUs = 0;
  /** Source length (µs) the clip's default `sourceOutUs` ends at. */
  int64_t sourceEndUs = 0;

  std::shared_ptr<PaOfflineEntry> bufferEntry;
  std::unique_ptr<PaMmapRegion> mapped;
  std::vector<float> ram;

  /** Bytes this source holds in RAM (a borrowed AudioBuffer is not counted). */
  size_t ramBytes() const;
  /** Bytes memory-mapped from a spool file. */
  size_t mappedBytes() const;
};

using SourcePtr = std::shared_ptr<const SourceData>;

/**
 * Decodes an audio file at `sampleRate` with at most `maxChannels` channels
 * (more are downmixed), into a spool file under `spoolDir`. Installed by the
 * platform (FFmpeg); without it file sources fail.
 */
using FileDecodeFn = std::function<Status(
    const std::string& path, int sampleRate, int maxChannels,
    const std::string& spoolDir, std::atomic<bool>* cancel,
    std::shared_ptr<SourceData>* out)>;

/**
 * Where a clip's source comes from and which part of it is needed (µs on the
 * source timeline, handles for crossfades included; `toUs < 0`: to the end).
 */
struct SourceNeed {
  SourceRef ref;
  int64_t fromUs = 0;
  int64_t toUs = -1;
};

/**
 * Builds and shares the sources of a mixer's plans. A source used by the
 * current plan is reused by the next one; a video range is decoded once and
 * reused by every clip that falls inside it.
 */
class SourceStore {
 public:
  SourceStore(int sampleRate, int maxChannels, std::string spoolDir);
  ~SourceStore();

  int sampleRate() const { return rate_; }
  int maxChannels() const { return maxChannels_; }

  /**
   * The source for `need`. Video sources fail with
   * `AUDIO_MIX_SOURCE_FAILED` when the clip has no decodable audio track; a
   * range the track does not cover gives an empty (silent) source.
   */
  Result<SourcePtr> Acquire(const SourceNeed& need, std::atomic<bool>* cancel);

  /**
   * Decode every video range exactly as asked instead of reusing a decoded
   * range that contains it (a decode that starts elsewhere differs in the
   * first samples). The export's track sound uses it to stay sample for
   * sample what a per-segment extraction gives.
   */
  void SetExactVideoRanges(bool exact) { exactVideo_ = exact; }

  /**
   * Frames `[fromFrame, toFrame)` of `base` played `speed` times as fast (see
   * `StretchPcm`), as a source of its own. Stretching is done once here, so
   * the render stays a pure function of the frame index and a seek lands
   * anywhere. The result is kept for the next plan while it is in use: an
   * unchanged clip is not stretched again. `originUs` / `sourceEndUs` are the
   * result's own time axis (see `SourceData`).
   */
  Result<SourcePtr> Stretch(const SourcePtr& base, int64_t fromFrame, int64_t toFrame,
                            double speed, bool keepPitch, int64_t originUs,
                            int64_t sourceEndUs, std::atomic<bool>* cancel);

  /** Native memory of the sources still alive. */
  void Memory(size_t* ramBytes, size_t* mappedBytes);

  static void SetFileDecoder(FileDecodeFn fn);

 private:
  Result<SourcePtr> FromBuffer(const std::string& id);
  Result<SourcePtr> FromFile(const std::string& ref, std::atomic<bool>* cancel);
  Result<SourcePtr> FromVideo(const std::string& id, int64_t fromUs, int64_t toUs,
                              std::atomic<bool>* cancel);

  struct VideoPiece {
    int64_t fromUs = 0;
    int64_t toUs = 0;
    std::weak_ptr<const SourceData> data;
  };

  struct StretchEntry {
    std::weak_ptr<const SourceData> base;
    int64_t from = 0;
    int64_t to = 0;
    double speed = 1.0;
    bool keepPitch = true;
    int64_t originUs = 0;
    int64_t sourceEndUs = 0;
    std::weak_ptr<const SourceData> data;
  };

  const int rate_;
  const int maxChannels_;
  const std::string spoolDir_;
  bool exactVideo_ = false;
  std::mutex mu_;
  std::map<std::string, std::weak_ptr<const SourceData>> whole_;
  std::map<std::string, std::vector<VideoPiece>> video_;
  std::vector<StretchEntry> stretched_;
};

/**
 * Resamples interleaved PCM per channel with the band-limited resampler into
 * `sink`, in blocks: the output never exists in memory as a whole. The blocks
 * add up to exactly `outFrames` frames (negative: `llround(frames * outRate /
 * inRate)`).
 */
bool ResampleInterleaved(const float* in, int64_t frames, int channels,
                         int inRate, int outRate, int64_t outFrames,
                         const PaResampleSink& sink, std::string* error);

/**
 * What a failed audio extraction of a video source means for the mix: a range
 * without audio samples (the track ends early or starts late, or the range is
 * under one sample) is silence; every other failure (a decoder or the
 * resampler failing, the spool) fails the mix with its own code instead of
 * playing silence.
 */
bool IsSilenceNotFailure(const Status& st, const AudioExtractResult& res);

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
