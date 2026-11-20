#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "VideoTypes.h"
#include "codec/CodecTypes.h"
#include "encode/ExportAudio.h"
#include "encode/ExportPlan.h"
#include "encode/ExportText.h"
#include "encode/OverlayCompositor.h"

#include <optional>

namespace sherpa_onnx {
namespace video {

/** Where the exported sound comes from. */
enum class ExportAudioSource {
  /** The clip's own audio track, cut like the picture (video-only when absent). */
  Track,
  /** No audio stream. */
  None,
  /** `VideoExportOptions::audioPcm`; its frame 0 is output time 0. */
  Pcm,
};

/** What the export is doing; reported with every progress event. */
enum class ExportPhase {
  /** Decoding the clip's audio track for the exported ranges. */
  Audio,
  /** Encoding the picture (and the sound alongside it). */
  Video,
  /** Writing the end of the file. */
  Finishing,
};

const char* ExportPhaseName(ExportPhase phase);

struct VideoExportOptions {
  VideoCodec codec = VideoCodec::H264;
  int bitrate = 2'000'000;
  /** Single range when `segments` is empty. `toUs < 0`: clip end. */
  int64_t fromUs = 0;
  int64_t toUs = -1;
  /** Ranges of the clip in output order; overrides `fromUs` / `toUs`. */
  std::vector<ExportRange> segments;
  int maxSide = 0;
  ExportAudioSource audioSource = ExportAudioSource::Track;
  std::shared_ptr<ExportPcmSource> audioPcm;
  /** Images blended over the picture, timed on the output timeline. */
  std::vector<ExportOverlaySpec> overlays;
  /** Switchable subtitle streams, cues on the output timeline. */
  std::vector<ExportTextTrackSpec> textTracks;
  std::optional<sherpa_onnx::codec::Policy> decodePolicy;
  std::optional<sherpa_onnx::codec::Policy> encodePolicy;
  sherpa_onnx::codec::Decision decoderDecision;
  sherpa_onnx::codec::Decision encoderDecision;
};

class VideoExportSession {
 public:
  /**
   * `percent` is monotonic over the whole job (0..100, 100 exactly once at the
   * end); `encodedUs` is the output time written so far. Called only when the
   * percent or the phase changes.
   */
  using ProgressFn =
      std::function<void(int percent, int64_t encodedUs, ExportPhase phase)>;

  static Status Run(const std::string& bufferId, const std::string& outPath,
                    const std::string& format, VideoExportOptions& opts,
                    std::atomic<bool>* cancel, ProgressFn progress);
};

}  // namespace video
}  // namespace sherpa_onnx
