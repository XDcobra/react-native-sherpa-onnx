#include "encode/CompositionSources.h"

#include <algorithm>

#include "VideoRegistry.h"
#include "compose/ColorStage.h"
#include "compose/ImageDecode.h"

namespace sherpa_onnx {
namespace video {

Status LoadComposition(const std::string& json, const std::shared_ptr<VideoEntry>& main,
                       const std::string& mainId, LoadedComposition* out) {
  *out = LoadedComposition();
  Status st = compose::ParseCompositionJson(json, &out->spec);
  if (!st.ok) return st;
  out->videos.push_back(main);
  out->ids.push_back(mainId);
  for (size_t i = 0; i < out->spec.sources.size(); ++i) {
    const compose::CompositionSourceSpec& s = out->spec.sources[i];
    if (s.image) {
      out->videos.push_back(nullptr);
      out->ids.push_back("");
      continue;
    }
    auto entry = VideoRegistry::Instance().Get(s.bufferId);
    if (!entry) return Status::Fail(kErrBufferNotFound, "composition source " + s.bufferId);
    if (entry->state() == VideoBufferState::Recording) {
      return Status::Fail(kErrInvalidState,
                          "composition source " + s.bufferId + " is still recording");
    }
    if (entry->packets() == nullptr || entry->timeline() == nullptr || entry->timeline()->empty()) {
      return Status::Fail(kErrInvalidArgument,
                          "composition source " + s.bufferId + " has no video frames");
    }
    out->videos.push_back(entry);
    out->ids.push_back(s.bufferId);
  }
  return Status::Ok();
}

std::vector<const Timeline*> LoadedTimelines(const LoadedComposition& loaded) {
  std::vector<const Timeline*> t;
  for (const auto& v : loaded.videos) t.push_back(v ? v->timeline() : nullptr);
  return t;
}

Status BuildLoadedPlan(const LoadedComposition& loaded, std::vector<ExportRange> ranges, int fps,
                       ExportPlan* plan) {
  const auto& pieces = loaded.spec.pieces;
  if (!pieces.empty()) {
    if (pieces.size() != ranges.size()) {
      return Status::Fail(kErrInvalidArgument,
                          "composition: " + std::to_string(pieces.size()) + " segment sources for " +
                              std::to_string(ranges.size()) + " segments");
    }
    for (size_t i = 0; i < ranges.size(); ++i) ranges[i].source = pieces[i];
  }
  std::vector<PlanSourceBounds> bounds;
  for (const auto& v : loaded.videos) {
    PlanSourceBounds b;
    if (v) {
      b.startUs = v->timeline()->startUs();
      b.endUs = v->timeline()->endUs();
    } else {
      b.image = true;
    }
    bounds.push_back(b);
  }
  Status st = BuildCompositionPlan(ranges, bounds, plan);
  if (!st.ok) return st;
  compose::SnapPlanToFrames(LoadedTimelines(loaded), fps, plan);
  return Status::Ok();
}

Status AddLoadedSources(const LoadedComposition& loaded, int canvasWidth, int canvasHeight,
                        SourceTextures* textures, compose::CompositionInput* in) {
  in->sources.clear();
  const int side = compose::ImageDecodeSide(canvasWidth, canvasHeight);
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
      s.color.bitDepth = t.bitDepth > 8 ? t.bitDepth : 8;
    } else {
      const std::string& path = loaded.spec.sources[k - 1].imagePath;
      compose::DecodedImage img;
      Status st = compose::DecodeImageFile(path, side, &img);
      if (!st.ok) return st;
      compose::GpuDevice* device = textures->device;
      compose::TextureDesc td;
      td.format = compose::TextureFormat::Rgba8;
      td.width = img.width;
      td.height = img.height;
      auto tex = device->CreateTexture(td);
      if (!tex.ok()) return tex.status;
      textures->textures.push_back(tex.value);
      compose::TextureUpload up;
      up.data = img.rgba.data();
      up.stride = static_cast<size_t>(img.width) * 4;
      up.width = img.width;
      up.height = img.height;
      st = device->UploadTexture(tex.value, up);
      if (!st.ok) return st;
      compose::SourceRef r;
      r.kind = compose::DrawKind::Image;
      r.sourceIndex = static_cast<int>(k);
      r.width = img.width;
      r.height = img.height;
      r.color = compose::ImageSourceColor();
      r.alpha = compose::AlphaMode::Premultiplied;
      r.texture = tex.value;
      s.width = img.width;
      s.height = img.height;
      s.displayWidth = img.width;
      s.displayHeight = img.height;
      s.image = r;
    }
    in->sources.push_back(s);
  }
  in->layers.clear();
  for (const auto& l : loaded.spec.layers) in->layers.push_back(l.layer);
  return Status::Ok();
}

compose::DecodeStream StreamOf(const VideoTrackInfo& t) {
  compose::DecodeStream s;
  s.codec = VideoCodecName(t.codec);
  s.width = t.codedWidth;
  s.height = t.codedHeight;
  s.fps = t.nominalFps.num > 0 && t.nominalFps.den > 0
              ? static_cast<double>(t.nominalFps.num) / t.nominalFps.den
              : 30.0;
  return s;
}

Status PlanCompositionDecoders(const compose::Composition& comp, const LoadedComposition& loaded,
                               int64_t leadFrames, std::vector<compose::SourceUse>* uses,
                               compose::DecoderPlan* plan) {
  uses->clear();
  for (int k = 0; k < comp.sourceCount(); ++k) {
    if (!comp.UsesVideo(k) || static_cast<size_t>(k) >= loaded.videos.size() ||
        !loaded.videos[static_cast<size_t>(k)]) {
      continue;
    }
    compose::SourceUse u;
    u.source = k;
    u.stream = StreamOf(loaded.videos[static_cast<size_t>(k)]->packets()->track());
    int64_t first = 0;
    int64_t past = 0;
    comp.SourceSpan(k, &first, &past);
    u.first = std::max<int64_t>(0, first - leadFrames);
    u.past = past;
    uses->push_back(u);
  }
  return compose::DecoderBudget::Instance().Plan(*uses, plan);
}

}  // namespace video
}  // namespace sherpa_onnx
