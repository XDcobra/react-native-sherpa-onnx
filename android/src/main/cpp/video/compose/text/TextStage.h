#pragma once

#include <memory>
#include <string>

#include "VideoTypes.h"
#include "compose/GpuDevice.h"
#include "compose/GpuExportPlatform.h"
#include "compose/Renderer.h"
#include "compose/SceneBuilder.h"
#include "compose/text/TextAtlas.h"
#include "compose/text/TextRaster.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

/**
 * The text stage of one export or preview (E26): the platform's text engine
 * and the atlas that caches its bitmaps. Put it after the `Renderer` so it is
 * destroyed first (the atlas releases its textures into the device).
 *
 *     TextStage texts;
 *     texts.Prepare(json, platform, &input);       // before Composition::Prepare
 *     auto comp = Composition::Prepare(input);
 *     texts.Attach(comp.value, device, &renderer); // before the first Render
 */
struct TextStage {
  /**
   * Parses the texts JSON (empty = none) and puts the texts and the engine into
   * `input`. Fails with `VIDEO_INVALID_ARGUMENT` for a bad description and
   * `VIDEO_BUFFER_INVALID_STATE` when the platform has no text engine.
   */
  Status Prepare(const std::string& textsJson, GpuExportPlatform* platform, CompositionInput* input);

  /** Gives `renderer` its bitmaps. A no-op without texts. */
  void Attach(const Composition& composition, GpuDevice* device, Renderer* renderer);

  bool active() const { return raster != nullptr; }

  std::unique_ptr<TextRasterizer> raster;
  std::unique_ptr<TextAtlas> atlas;
};

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
