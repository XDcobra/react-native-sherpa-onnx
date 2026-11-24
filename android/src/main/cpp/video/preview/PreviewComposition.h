#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "VideoEntry.h"
#include "VideoTypes.h"
#include "compose/CompositionDescription.h"
#include "compose/SceneBuilder.h"
#include "encode/ExportPlan.h"
#include "encode/OverlayCompositor.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

/** Where a composition preview's sound comes from. */
enum class CompositionAudio : uint8_t {
  /** The clip's own track, cut like the picture (as `exportVideo`'s default). */
  Track = 0,
  /** Silent picture. */
  None,
  /** A mixer attached with `attachToPreview`. */
  Mix,
};

/**
 * What a composition preview shows: the same description `exportVideo` takes
 * (segments of the clip and blanks, overlays), on the output timeline. The
 * description grows with the export's: canvas and framing (E23), layers
 * (E24), text (E26) and colour (E25) join it here, and the preview and the
 * export read them through `compose::CompositionInput`
 * (`compose/CompositionDescription.h`).
 */
struct PreviewCompositionSpec {
  /** Empty: the whole clip as one range. */
  std::vector<ExportRange> segments;
  std::vector<ExportOverlaySpec> overlays;
  /**
   * The overlays' images, decoded and premultiplied for the canvas at
   * `SetComposition` (the files are only open during that call). Empty: the
   * compositor loads `overlays[i].imagePath` itself.
   */
  std::vector<OverlayImage> overlayImages;
  CompositionAudio audio = CompositionAudio::Track;
};

/**
 * The plan of a composition on the clip: `segments` (or the whole clip),
 * clamped like the export does. Not yet on whole frames.
 */
inline Status BuildPreviewPlan(VideoEntry& entry, const PreviewCompositionSpec& spec,
                               ExportPlan* plan) {
  const Timeline* tl = entry.timeline();
  if (tl == nullptr || tl->frameCount() <= 0) {
    return Status::Fail(kErrInvalidArgument, "composition preview without samples");
  }
  std::vector<ExportRange> ranges = spec.segments;
  if (ranges.empty()) {
    ExportRange whole;
    whole.fromUs = tl->startUs();
    whole.toUs = tl->endUs();
    ranges.push_back(whole);
  }
  return BuildExportPlan(ranges, tl->startUs(), tl->endUs(), plan);
}

/**
 * The timing of a composition without a GPU: the export's plan laid out on
 * whole frames (`compose::Composition`: the one rule for export, stills,
 * thumbnails and preview). The player uses it for the duration, the seek and
 * step targets and the sound's plan; the compositor builds the same
 * composition with the decoder's colour range for its scenes.
 */
inline Result<compose::Composition> BuildPreviewTiming(VideoEntry& entry,
                                                       const PreviewCompositionSpec& spec) {
  Result<compose::Composition> r;
  ExportPlan plan;
  Status st = BuildPreviewPlan(entry, spec, &plan);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  const VideoTrackInfo& t = entry.packets()->track();
  const Timeline* tl = entry.timeline();
  const int fps = compose::ExportFps(tl, t.nominalFps);
  compose::CompositionInput in;
  int w = 0;
  int h = 0;
  st = compose::MainInput(t, tl, plan, fps, 0, {}, &in, &w, &h);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  compose::SetOutputColour(t, t.range, &in);
  return compose::Composition::Prepare(std::move(in));
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
