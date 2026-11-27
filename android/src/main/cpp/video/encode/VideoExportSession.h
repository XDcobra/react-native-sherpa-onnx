#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "VideoTypes.h"
#include "codec/CodecTypes.h"
#include "compose/FramingWire.h"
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
  /** Waiting: the GPU is not available (iOS, the app left the foreground). */
  Paused,
  /** Running again after a pause. */
  Resumed,
};

const char* ExportPhaseName(ExportPhase phase);

/** What a GPU export ran on (filled by the export; logs and the JS result). */
struct ExportReport {
  /** The compositor's device ("gles3 <GPU>", "metal <GPU>"). */
  std::string renderer;
  /** How decoded frames reached the GPU ("surface-texture", "yuv-target", "pixel-buffer", "upload"). */
  std::string decodePath;
  /** The encoder's input ("surface", "pixel-buffer-pool", "buffers") and why. */
  std::string encoderInput;
  std::string encoderInputWhy;
  /** What the encoder colour plan decided (Surface encoders: the probe). */
  std::string colourPlan;
  /** The description written into the stream and the container. */
  ColorDescription color;
  /** E25: "sdr", "hlg" or "pq"; the output's bits per sample. */
  std::string dynamicRange = "sdr";
  int bitDepth = 8;
  /** E25: the static HDR metadata written (keep-HDR PQ), Dolby Vision written ("none" / "8.4"). */
  HdrStaticInfo hdr;
  std::string dolbyVision = "none";
  int64_t frames = 0;
  /** Frames the decoder(s) produced, and their seeks (segments, fallback). */
  int64_t decodedFrames = 0;
  int decoderSeeks = 0;
  /** Picture time: decode + compose + encode + mux, ms. */
  double videoMs = 0;
  /** Before the first frame: device, decoder, colour probes, encoder, ms. */
  double setupMs = 0;
  /** Recording the frames on the GPU, waiting for a free encoder slot, binding decoded frames, ms. */
  double renderMs = 0;
  double encoderWaitMs = 0;
  /** Parts of `renderMs` (scene, `to_output`, submission) and the window swaps, ms. */
  double sceneMs = 0;
  double recordMs = 0;
  double submitMs = 0;
  double presentMs = 0;
  double bindMs = 0;
  /** Frames the export had to wait for from the decoder (decode was the limit). */
  int64_t decodeWaits = 0;
  /** Video decoders open at once at the peak (E24: one per video source shown together). */
  int decoders = 0;
  int configAfterFrames = 0;
  bool configByFlush = false;
  int width = 0;
  int height = 0;
  int64_t durationUs = 0;
  /** Times the export paused (iOS: the app left the foreground). */
  int pauses = 0;
};

/** The report as JSON for the JS result (`ExportVideoReport`). */
std::string ExportReportToJson(const ExportReport& report);

struct VideoExportOptions {
  VideoCodec codec = VideoCodec::H264;
  int bitrate = 2'000'000;
  /**
   * Single range when `segments` is empty. Negative `fromUs`: not given (the
   * seekable start); `toUs < 0`: clip end.
   */
  int64_t fromUs = -1;
  int64_t toUs = -1;
  /** Ranges of the clip in output order; overrides `fromUs` / `toUs`. */
  std::vector<ExportRange> segments;
  int maxSide = 0;
  /**
   * E23: the canvas and per-segment looks, `compose::FramingWire` (empty =
   * the export's own size, no framing).
   */
  compose::FramingWire framing;
  ExportAudioSource audioSource = ExportAudioSource::Track;
  std::shared_ptr<ExportPcmSource> audioPcm;
  /** Images blended over the picture, timed on the output timeline. */
  std::vector<ExportOverlaySpec> overlays;
  /**
   * E26 texts burned into the picture, as the JSON array `ParseTexts` reads
   * (empty = none). The platform's text engine lays them out and draws them
   * on the compositor; nothing is rasterised in JS.
   */
  std::string textsJson;
  /**
   * E24 / E15 / E16: the composition's further sources (videos by buffer id,
   * images by path), each segment's source and the layers, as the JSON
   * object `compose::ParseCompositionJson` reads (empty = the clip alone).
   */
  std::string compositionJson;
  /** Switchable subtitle streams, cues on the output timeline. */
  std::vector<ExportTextTrackSpec> textTracks;
  std::optional<sherpa_onnx::codec::Policy> decodePolicy;
  std::optional<sherpa_onnx::codec::Policy> encodePolicy;
  sherpa_onnx::codec::Decision decoderDecision;
  sherpa_onnx::codec::Decision encoderDecision;
  ExportReport report;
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
