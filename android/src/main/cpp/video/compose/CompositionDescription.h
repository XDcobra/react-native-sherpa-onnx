#pragma once

#include "../../common/SoReleaseNoThrow.h"
#include <cstdint>
#include <memory>
#include <vector>

#include "VideoEntry.h"
#include "VideoTypes.h"
#include "compose/ColorStage.h"
#include "compose/GpuDevice.h"
#include "compose/SceneBuilder.h"
#include "encode/ExportPlan.h"
#include "encode/OverlayCompositor.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The one place that turns a description (the clip, its plan on the output
 * timeline, the overlays) into a `CompositionInput`. The export, the stills
 * and the preview all call these, so a preview frame is the export frame by
 * construction. Canvas, layers, text and colour (E23..E26) are added here,
 * once, for every path.
 */

/**
 * The main source and the plan of a composition (E3 overlays are added by
 * `UploadOverlays`). `framing` is the canvas and per-piece looks (E23,
 * `FramingWire`; empty = the clip's own size); `outW` x `outH` is the
 * canvas size (`CanvasOutputSize`).
 */
inline Status MainInput(const VideoTrackInfo& t, const Timeline* timeline, const ExportPlan& plan,
                        int fps, int maxSide, const FramingWire& framing,
                        CompositionInput* in, int* outW, int* outH) {
  FramingSpec spec;
  Status st = ParseFraming(framing, plan.pieces.size(), &spec);
  if (!st.ok) return st;
  st = ValidateCanvas(spec.canvas);
  if (!st.ok) return st;
  in->canvas = spec.canvas;
  in->looks = spec.looks;
  in->plan = plan;
  in->main.timeline = timeline;
  in->main.width = t.codedWidth;
  in->main.height = t.codedHeight;
  in->main.displayWidth = t.displayWidth;
  in->main.displayHeight = t.displayHeight;
  in->main.transform = t.transform;
  in->main.nominalFps = t.nominalFps;
  in->fps = fps;
  in->maxSide = maxSide;
  in->output = OutputColorForExport(t, t.range, true);
  in->main.color = SourceColorForTrack(t, t.range);
  CanvasOutputSize(spec.canvas, t.displayWidth, t.displayHeight, t.codedWidth, t.codedHeight,
                   t.transform.rotationDegrees, maxSide, outW, outH);
  return Status::Ok();
}

/** Without a canvas: the clip at its own size. */
inline void MainInput(const VideoTrackInfo& t, const Timeline* timeline, const ExportPlan& plan,
                      int fps, int maxSide, CompositionInput* in, int* outW, int* outH) {
  (void)MainInput(t, timeline, plan, fps, maxSide, FramingWire(), in, outW, outH);
}

inline Status MainInput(const std::shared_ptr<VideoEntry>& entry, const ExportPlan& plan, int fps,
                        int maxSide, const FramingWire& framing, CompositionInput* in,
                        int* outW, int* outH) {
  return MainInput(entry->packets()->track(), entry->timeline(), plan, fps, maxSide, framing, in,
                   outW, outH);
}

/**
 * The output colour: the source's primaries, curve and matrix in `pixelRange`
 * (the range of the first decoder, as on the CPU path), every field written
 * (bug B: untagged sources had no description).
 */
inline OutputColor SetOutputColour(const VideoTrackInfo& t, ColorRange pixelRange,
                                   const OutputRequest& request, CompositionInput* in,
                                   bool* keptHdr = nullptr) {
  // E25: SDR by default (an HDR clip is tone mapped), keep-HDR on request.
  OutputColor declared = OutputColorForRequest(t, pixelRange, request, keptHdr);
  CompleteOutputTag(&declared);
  in->output = declared;
  in->main.color = SourceColorForTrack(t, pixelRange);
  in->main.color.bitDepth = t.bitDepth > 8 ? t.bitDepth : 8;
  return declared;
}

/** Stills, thumbnails and the SDR preview: always SDR. */
inline OutputColor SetOutputColour(const VideoTrackInfo& t, ColorRange pixelRange,
                                   CompositionInput* in) {
  return SetOutputColour(t, pixelRange, OutputRequest{}, in);
}

/** Overlay textures of one composition, released through the device. */
struct OverlayTextures {
  GpuDevice* device = nullptr;
  std::vector<uint32_t> textures;
  OverlayTextures() = default;
  OverlayTextures(const OverlayTextures&) = delete;
  OverlayTextures& operator=(const OverlayTextures&) = delete;
  ~OverlayTextures() { sherpaonnx::SoReleaseNoThrow([this] { Release(); }); }
  void Release() {
    if (device != nullptr) {
      for (uint32_t t : textures) device->ReleaseTexture(t);
    }
    textures.clear();
  }
};

/** One decoded overlay image uploaded as a texture of `textures`, added to `in`. */
inline Status UploadOverlayImage(const ExportOverlaySpec& spec, const OverlayImage& img,
                                 OverlayTextures* textures, CompositionInput* in) {
  GpuDevice* device = textures->device;
  TextureDesc td;
  td.format = TextureFormat::Rgba8;
  td.width = img.width;
  td.height = img.height;
  auto tex = device->CreateTexture(td);
  if (!tex.ok()) return tex.status;
  textures->textures.push_back(tex.value);
  TextureUpload up;
  up.data = img.rgba.data();
  up.stride = static_cast<size_t>(img.width) * 4;
  up.width = img.width;
  up.height = img.height;
  Status st = device->UploadTexture(tex.value, up);
  if (!st.ok) return st;
  OverlayInput o;
  o.spec = spec;
  o.image.kind = DrawKind::Image;
  o.image.width = img.width;
  o.image.height = img.height;
  o.image.color = ImageSourceColor();
  o.image.alpha = AlphaMode::Premultiplied;
  o.image.texture = tex.value;
  in->overlays.push_back(o);
  return Status::Ok();
}

/** E3 overlays: decoded, premultiplied, uploaded once, added to `in`. */
inline Status UploadOverlays(const std::vector<ExportOverlaySpec>& overlays, int outW, int outH,
                             OverlayTextures* textures, CompositionInput* in) {
  for (size_t i = 0; i < overlays.size(); ++i) {
    OverlayImage img;
    auto st = LoadOverlayImage(overlays[i], i, outW, outH, &img);
    if (!st.ok) return st;
    st = UploadOverlayImage(overlays[i], img, textures, in);
    if (!st.ok) return st;
  }
  return Status::Ok();
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
