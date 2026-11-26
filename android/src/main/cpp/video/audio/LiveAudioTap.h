#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

class VideoEntry;
struct PcmChunk;

/**
 * Decodes a recording live video buffer's audio into mono PCM for a live
 * AudioBuffer. The PCM starts at the oldest audio packet the buffer holds when
 * the tap starts (`mediaStartUs`). Audio the buffer drops before the tap reads
 * it is skipped, not filled: each skip of more than 1 ms emits the live video
 * event `audioTapGap` `{ sampleIndex, mediaTimeMs, skippedMs }` (from PCM
 * sample `sampleIndex` on, the media time is `mediaTimeMs`; `skippedMs` of
 * audio is missing before it).
 */
class LiveAudioTap {
 public:
  using SamplesFn = std::function<void(const float* samples, int n, int sampleRate)>;

  /**
   * `targetRate` <= 0 keeps the source rate. `mediaStartUs` (optional) gets
   * the media time of PCM sample 0: the first sample of the oldest packet held
   * (at the stream's start the encoder priming is dropped when the demuxer
   * reports its length, `initialPaddingSamples`). Without any audio packet
   * yet: the stream's first one.
   */
  Status Start(std::shared_ptr<VideoEntry> entry, int targetRate, SamplesFn fn,
               int64_t* mediaStartUs = nullptr);
  void Stop();
  bool running() const { return run_.load(); }

 private:
  void Loop();
  /** Mono, resampled to the target rate, handed to `fn_`. */
  void Deliver(const PcmChunk& chunk);
  void EmitGap(int64_t atUs, int64_t skippedUs);

  std::shared_ptr<VideoEntry> entry_;
  SamplesFn fn_;
  int targetRate_ = 0;  // 0: the source rate
  std::atomic<bool> run_{false};
  std::thread th_;

  // Pinned in Start: the first packet the PCM comes from.
  int64_t startIndex_ = 0;
  bool haveFirst_ = false;
  EncodedPacket first_;
  AudioTrackInfo decodeTrack_;
  int64_t mediaStartUs_ = 0;

  // Loop state (the tap thread only).
  int64_t delivered_ = 0;        // PCM samples handed to fn_
  bool needAnchor_ = true;       // next chunk starts a stretch without gaps
  int64_t anchorUs_ = 0;         // media time of the stretch's first sample
  int anchorRate_ = 0;           // source rate of the stretch
  int64_t inFrames_ = 0;         // source frames of the stretch so far
  int64_t outFrames_ = 0;        // output frames of the stretch so far
  int64_t expectedNextUs_ = 0;   // media time the next sample has without a gap
  std::vector<float> mono_;
  std::vector<float> out_;
};

}  // namespace video
}  // namespace sherpa_onnx
