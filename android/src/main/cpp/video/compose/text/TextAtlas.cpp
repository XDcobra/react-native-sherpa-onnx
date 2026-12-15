#include "compose/text/TextAtlas.h"
#include "../../../common/SoReleaseNoThrow.h"

#include <vector>

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

TextAtlas::TextAtlas(GpuDevice* device, TextRasterizer* rasterizer,
                     std::shared_ptr<const TextRunList> runs, size_t budgetBytes)
    : device_(device), rasterizer_(rasterizer), runs_(std::move(runs)), budget_(budgetBytes) {}

TextAtlas::~TextAtlas() {
  for (auto& kv : entries_) sherpaonnx::SoReleaseNoThrow([&] { Release(&kv.second); });
}

void TextAtlas::Release(Entry* e) {
  for (uint32_t& t : e->textures) {
    if (t != 0) {
      device_->ReleaseTexture(t);
      t = 0;
    }
  }
  stats_.cachedBytes -= e->bytes;
  e->bytes = 0;
}

void TextAtlas::BeginScene() {
  ++scene_;
  // Drop the least recently used entries that the previous scene did not show.
  while (stats_.cachedBytes > budget_) {
    auto victim = entries_.end();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
      if (it->second.lastScene + 1 >= scene_) continue;
      if (victim == entries_.end() || it->second.lastScene < victim->second.lastScene) {
        victim = it;
      }
    }
    if (victim == entries_.end()) break;
    Release(&victim->second);
    entries_.erase(victim);
    ++stats_.evicted;
  }
  stats_.entries = entries_.size();
}

Status TextAtlas::Make(const TextRun& run, Entry* entry) {
  TextLayout layout = run.layout;
  TextLayers layers;
  Status st = rasterizer_->Render(run.request, &layout, &layers);
  if (!st.ok) return st;
  if (layout.width != run.layout.width || layout.height != run.layout.height) {
    return Status::Fail(kErrComposeTextFailed, "the text engine's layers changed size since the layout");
  }
  const size_t expected = static_cast<size_t>(layout.width) * static_cast<size_t>(layout.height) * 4;
  for (int l = 0; l < kTextLayerCount; ++l) {
    const std::vector<uint8_t>& px = layers.layer[l];
    if (px.empty()) continue;
    if (px.size() != expected) {
      return Status::Fail(kErrComposeTextFailed, "the text engine returned a layer of the wrong size");
    }
    TextureDesc td;
    td.format = TextureFormat::Rgba8;
    td.width = layout.width;
    td.height = layout.height;
    auto tex = device_->CreateTexture(td);
    if (!tex.ok()) return tex.status;
    entry->textures[l] = tex.value;
    entry->bytes += px.size();
    stats_.cachedBytes += px.size();
    TextureUpload up;
    up.data = px.data();
    up.stride = static_cast<size_t>(layout.width) * 4;
    up.width = layout.width;
    up.height = layout.height;
    st = device_->UploadTexture(tex.value, up);
    if (!st.ok) return st;
  }
  return Status::Ok();
}

uint32_t TextAtlas::TextureFor(uint64_t runId, int layer, std::string* error) {
  auto fail = [&](const std::string& m) -> uint32_t {
    if (error) *error = m;
    return 0;
  };
  if (!runs_ || runId >= runs_->size()) return fail("no such text");
  if (layer < 0 || layer >= kTextLayerCount) return fail("no such layer");
  const TextRun& run = (*runs_)[static_cast<size_t>(runId)];
  auto it = entries_.find(run.cacheKey);
  if (it == entries_.end()) {
    Entry entry;
    Status st = Make(run, &entry);
    if (!st.ok) {
      Release(&entry);
      return fail(st.errorMessage);
    }
    ++stats_.rasterised;
    it = entries_.emplace(run.cacheKey, entry).first;
    stats_.entries = entries_.size();
  } else {
    ++stats_.hits;
  }
  it->second.lastScene = scene_;
  const uint32_t t = it->second.textures[layer];
  if (t == 0) return fail("the text has no such layer");
  return t;
}

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
