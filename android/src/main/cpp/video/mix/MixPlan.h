#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

inline const char* kErrMixInvalidPlan = "AUDIO_MIX_INVALID_PLAN";
inline const char* kErrMixUnsupported = "AUDIO_MIX_UNSUPPORTED";
inline const char* kErrMixNotFound = "AUDIO_MIX_NOT_FOUND";
inline const char* kErrMixSourceFailed = "AUDIO_MIX_SOURCE_FAILED";
inline const char* kErrMixOutputFailed = "AUDIO_MIX_OUTPUT_FAILED";

/** Gain curve of a fade or crossfade, `t` in [0, 1] from silent to full. */
enum class FadeCurve : int {
  Linear = 0,
  /** sin(t·π/2): constant power when it meets its mirror (crossfades). */
  EqualPower = 1,
  /** t²(3 − 2t). */
  SCurve = 2,
  /** Linear in dB from −60 dB to 0 dB; exactly 0 at t = 0. */
  Exponential = 3,
};

enum class SourceKind : int {
  /** An offline AudioBuffer (`off_…`), read in place at the mix rate. */
  Buffer = 0,
  /** An audio file path, decoded once at the mix rate. */
  File = 1,
  /** The audio track of an offline VideoBuffer, decoded per needed range. */
  Video = 2,
};

struct SourceRef {
  SourceKind kind = SourceKind::Buffer;
  /**
   * Buffer id, video buffer id, or for a file `<identity>\n<path>` (the
   * identity keys the decoded file; a bare path is its own identity).
   */
  std::string ref;
  /** Audio track of a video source; only 0 (the clip's audio track) exists. */
  int track = 0;
};

struct Fade {
  int64_t durationUs = 0;
  FadeCurve curve = FadeCurve::Linear;
};

/** A gain value at a clip-local time (µs after the clip's `startUs`). */
struct GainPoint {
  int64_t timeUs = 0;
  double gain = 1.0;
};

/** A clip-local range `[fromUs, toUs)` that is silent. */
struct MuteRange {
  int64_t fromUs = 0;
  int64_t toUs = 0;
};

/**
 * One clip on the mix timeline: `[sourceInUs, sourceOutUs)` of its source,
 * placed at `startUs`.
 */
struct Clip {
  std::string id;
  SourceRef source;
  int64_t sourceInUs = 0;
  /** < 0: the end of the source. */
  int64_t sourceOutUs = -1;
  int64_t startUs = 0;
  double gain = 1.0;
  /** −1 (left) … 1 (right). Mono on a stereo mix: −3 dB pan law. */
  double pan = 0.0;
  Fade fadeIn;
  Fade fadeOut;
  std::vector<GainPoint> gainPoints;
  std::vector<MuteRange> muteRanges;
  /**
   * Playback speed 0.25..4: the clip covers `(out - in) / speed` of the
   * timeline. `keepPitch` (default) time-stretches; without it the clip is
   * resampled and the pitch follows the speed. Fades, gain points, mute
   * ranges and ducking are on the timeline, not the source.
   */
  double speed = 1.0;
  bool keepPitch = true;
};

/**
 * Lowers the `targets` by `amountDb` while any `triggers` clip plays
 * (its timeline range), ramping linearly in dB over `attackUs` / `releaseUs`.
 */
struct Ducking {
  std::vector<int> targets;
  std::vector<int> triggers;
  double amountDb = -12.0;
  int64_t attackUs = 50000;
  int64_t releaseUs = 300000;
};

/**
 * A crossfade at the seam where clip `from` ends and clip `to` starts. It
 * uses the sources' material past `from`'s out and before `to`'s in, and is
 * shortened to what is there.
 */
struct Crossfade {
  int from = -1;
  int to = -1;
  int64_t durationUs = 0;
  FadeCurve curve = FadeCurve::EqualPower;
};

struct MixPlan {
  int sampleRate = 48000;
  /** 1 or 2. */
  int channels = 2;
  /** < 0: the end of the last clip. */
  int64_t durationUs = -1;
  std::vector<Clip> clips;
  std::vector<Ducking> ducking;
  std::vector<Crossfade> crossfades;
};

/**
 * Reads the bridge's flat wire format (see `src/audiomix/wire.ts`):
 * `numbers` holds the header, clips, ducking and crossfades; `strings` holds
 * the clip ids followed by the source strings. Fails with
 * `AUDIO_MIX_INVALID_PLAN` for a malformed or out-of-range plan.
 */
Status DecodeMixPlanWire(const std::vector<double>& numbers,
                         const std::vector<std::string>& strings,
                         MixPlan* out);

/** Checks ranges and references (`speed` 0.25..4). */
Status ValidateMixPlan(const MixPlan& plan);

/** Builds the wire arrays for `plan` (tests and native callers). */
void EncodeMixPlanWire(const MixPlan& plan, std::vector<double>* numbers,
                       std::vector<std::string>* strings);

/** `llround(us · rate / 10⁶)`: the frame rule used everywhere in the mix. */
inline int64_t FramesAt(int64_t us, int rate) {
  return static_cast<int64_t>(
      std::llround(static_cast<double>(us) * rate / 1000000.0));
}

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
