#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "VideoTypes.h"
#include "mix/MixPlan.h"
#include "mix/MixSource.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

/** A ramp `[from, to)` on the timeline (frames) with its curve. */
struct Ramp {
  int64_t from = 0;
  int64_t to = 0;
  FadeCurve curve = FadeCurve::Linear;
};

/** One breakpoint of a piecewise-linear envelope (timeline frame, value). */
struct EnvPoint {
  double frame = 0.0;
  double value = 0.0;
};

/**
 * The ducking of one rule: `depth` 0 (no duck) … 1 (full `amountDb`) as a
 * piecewise-linear function of the timeline frame.
 */
struct DuckEnvelope {
  double amountDb = 0.0;
  std::vector<EnvPoint> depth;
};

/** A clip in frames, everything resolved; see `CompileMix`. */
struct CompiledClip {
  SourcePtr source;
  /**
   * For a clip with a speed: the source `source` was made from. The render
   * never reads it; holding it keeps the decoded source shared with the next
   * plan, so a changed plan does not decode or stretch an unchanged clip again.
   */
  SourcePtr base;
  /** Nominal timeline range `[start, end)`. */
  int64_t start = 0;
  int64_t end = 0;
  /** Range the clip sounds in, crossfade handles included. */
  int64_t activeStart = 0;
  int64_t activeEnd = 0;
  /** Source frame played at timeline frame `start`. */
  int64_t srcAtStart = 0;
  double gain = 1.0;
  /** Gains per output channel for each source channel: out[c] += src[s] · coef[s][c]. */
  float coef[2][2] = {{0, 0}, {0, 0}};
  Ramp fadeIn;
  Ramp fadeOut;
  /** Crossfade regions: `xIn` rises with the curve, `xOut` falls. */
  std::vector<Ramp> xIn;
  std::vector<Ramp> xOut;
  /** Timeline frames, sorted. */
  std::vector<EnvPoint> gainPoints;
  /** Silent `[from, to)` with `muteRamp` frames of ramp outside each edge. */
  std::vector<std::pair<int64_t, int64_t>> mutes;
  int64_t muteRamp = 0;
  /** Indices into `CompiledMix::ducks`. */
  std::vector<int> ducks;
};

/** An applied crossfade after shortening to the available material. */
struct CrossfadeInfo {
  int from = -1;
  int to = -1;
  int64_t startFrame = 0;
  int64_t endFrame = 0;
};

struct CompiledMix {
  int sampleRate = 48000;
  int channels = 2;
  int64_t frames = 0;
  std::vector<CompiledClip> clips;
  std::vector<DuckEnvelope> ducks;
  std::vector<CrossfadeInfo> crossfades;
};

using CompiledPtr = std::shared_ptr<const CompiledMix>;

/**
 * Source material (µs) a stretched clip takes beyond its range and handles,
 * so the stretcher is warm at the clip's edges instead of starting cold.
 */
inline constexpr int64_t kStretchContextUs = 150000;

/** Source time (µs) a clip takes before its in and after its out. */
struct SourceMargin {
  int64_t beforeUs = 0;
  int64_t afterUs = 0;
};

/**
 * Per clip: the crossfade handles on the source (timeline handles times the
 * clip's speed), plus `kStretchContextUs` for a stretched clip.
 */
std::vector<SourceMargin> SourceMargins(const MixPlan& plan);

/**
 * What each clip of `plan` needs from its source (µs on the source
 * timeline, crossfade handles included).
 */
std::vector<SourceNeed> SourceNeeds(const MixPlan& plan);

/**
 * Turns `plan` with its acquired `sources` (one per clip) into frames. Fails
 * with `AUDIO_MIX_INVALID_PLAN` for a crossfade between clips that do not meet.
 */
Status CompileMix(const MixPlan& plan, const std::vector<SourcePtr>& sources,
                  CompiledMix* out);

/** Value of a fade-in `curve` at `t` in [0, 1] (0 silent, 1 full). */
double CurveValue(FadeCurve curve, double t);

/** Length of the ramp at each edge of a mute range. */
inline constexpr int64_t kMuteRampUs = 5000;

/**
 * Renders frames `[from, from + count)` into `out` (interleaved,
 * `mix.channels` per frame). A pure function of the frame index: any split
 * into calls gives the same samples. Frames outside `[0, mix.frames)` are
 * silence.
 */
void RenderMix(const CompiledMix& mix, int64_t from, int count, float* out);

/** Peak and RMS per channel of `[from, to)` of the mix. */
struct Levels {
  float peak[2] = {0, 0};
  float rms[2] = {0, 0};
  int64_t frames = 0;
};
Levels MeasureMix(const CompiledMix& mix, int64_t from, int64_t to);

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
