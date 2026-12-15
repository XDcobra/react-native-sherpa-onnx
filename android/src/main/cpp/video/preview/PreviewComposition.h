#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "VideoEntry.h"
#include "VideoTypes.h"
#include "compose/CompositionDescription.h"
#include "compose/SceneBuilder.h"
#include "encode/CompositionSources.h"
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
  /**
   * E23: the canvas and one look per segment (`compose::FramingWire`, as
   * `exportVideo` sends it); empty = the clip's own size.
   */
  compose::FramingWire framing;
  /** E24: further sources, segment sources and layers (`compose::ParseCompositionJson`). */
  std::string compositionJson;
  /**
   * The sources of `compositionJson` resolved at `SetComposition` (their video
   * entries stay alive with the composition); null = the clip alone.
   */
  std::shared_ptr<const LoadedComposition> loaded;
  /** Keeps platform LUT paths readable when a renderer attaches or is rebuilt. */
  std::shared_ptr<const void> lutFileLease;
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
  if (spec.loaded) {
    // E24: each segment on its own source (snapped later by `Composition::Prepare`).
    const int fps = compose::ExportFps(tl, entry.packets()->track().nominalFps);
    return BuildLoadedPlan(*spec.loaded, std::move(ranges), fps, plan);
  }
  return BuildExportPlan(ranges, tl->startUs(), tl->endUs(), plan);
}

/**
 * E24: the composition's sources and layers for its timing only (no GPU): the
 * videos' tracks, the images as placeholders of their own size (their pixels
 * do not change the timing).
 */
inline void AddTimingSources(const LoadedComposition& loaded, compose::CompositionInput* in) {
  in->sources.clear();
  for (size_t k = 1; k < loaded.sourceCount(); ++k) {
    compose::VideoSourceInfo s;
    if (loaded.videos[k]) {
      const VideoTrackInfo& t = loaded.videos[k]->packets()->track();
      s.timeline = loaded.videos[k]->timeline();
      s.width = t.codedWidth;
      s.height = t.codedHeight;
      s.displayWidth = t.displayWidth;
      s.displayHeight = t.displayHeight;
      s.transform = t.transform;
      s.nominalFps = t.nominalFps;
      s.color = compose::SourceColorForTrack(t, t.range);
    } else {
      s.width = s.height = s.displayWidth = s.displayHeight = 16;
      compose::SourceRef r;
      r.kind = compose::DrawKind::Image;
      r.width = r.height = 16;
      r.texture = 1;  // timing only: never drawn
      r.color = compose::ImageSourceColor();
      r.alpha = compose::AlphaMode::Premultiplied;
      s.image = r;
    }
    in->sources.push_back(s);
  }
  in->layers.clear();
  for (const auto& l : loaded.spec.layers) in->layers.push_back(l.layer);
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
  st = compose::MainInput(t, tl, plan, fps, 0, spec.framing, &in, &w, &h);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  compose::SetOutputColour(t, t.range, &in);
  if (spec.loaded) AddTimingSources(*spec.loaded, &in);
  return compose::Composition::Prepare(std::move(in));
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
