#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "compose/GpuDevice.h"
#include "compose/Renderer.h"
#include "compose/text/TextRuns.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

/**
 * The texture cache of the texts of one composition (E26). A text is
 * rasterised by the platform engine the first time a scene shows it (all its
 * layers at once), uploaded as RGBA8 premultiplied textures and kept per cache
 * key, so a caption that is shown for 100 frames is drawn once and an
 * identical caption (same text and style, another time or position) shares the
 * bitmaps. When the cached bytes pass the budget, the least recently used
 * entries that no scene of the last frame showed are dropped at the next
 * scene's start; the device defers the release of a texture a submitted
 * command still reads.
 *
 * Used from the compositor's render thread only.
 */
class TextAtlas : public TextTextureProvider {
 public:
  struct Stats {
    /** Texts rasterised (one per cache miss). */
    int rasterised = 0;
    int hits = 0;
    int evicted = 0;
    size_t cachedBytes = 0;
    size_t entries = 0;
  };

  TextAtlas(GpuDevice* device, TextRasterizer* rasterizer, std::shared_ptr<const TextRunList> runs,
            size_t budgetBytes = 64u << 20);
  ~TextAtlas() override;
  TextAtlas(const TextAtlas&) = delete;
  TextAtlas& operator=(const TextAtlas&) = delete;

  void BeginScene() override;
  uint32_t TextureFor(uint64_t runId, int layer, std::string* error) override;

  const Stats& stats() const { return stats_; }

 private:
  struct Entry {
    uint32_t textures[kTextLayerCount] = {0, 0, 0, 0};
    size_t bytes = 0;
    uint64_t lastScene = 0;
  };

  Status Make(const TextRun& run, Entry* entry);
  void Release(Entry* entry);

  GpuDevice* device_;
  TextRasterizer* rasterizer_;
  std::shared_ptr<const TextRunList> runs_;
  size_t budget_;
  uint64_t scene_ = 0;
  std::map<std::string, Entry> entries_;
  Stats stats_;
};

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
