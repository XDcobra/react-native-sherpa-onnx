#include "compose/text/TextStage.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

Status TextStage::Prepare(const std::string& textsJson, GpuExportPlatform* platform,
                          CompositionInput* input) {
  // A rebuilt composition (a live clip grew, an update) lays the texts out
  // again. The atlas the renderer draws from stays until `Attach` replaces it:
  // a rebuild that fails after this keeps the old composition, and with it the
  // old atlas and the engine both refer to.
  if (textsJson.empty()) return Status::Ok();
  auto parsed = ParseTexts(textsJson);
  if (!parsed.ok()) return parsed.status;
  if (parsed.value.empty()) return Status::Ok();
  if (!raster) raster = platform->CreateTextRasterizer();
  if (!raster) {
    return Status::Fail(kErrComposeTextFailed, "this platform has no text engine for the compositor");
  }
  input->texts = std::move(parsed.value);
  input->textRasterizer = raster.get();
  return Status::Ok();
}

void TextStage::Attach(const Composition& composition, GpuDevice* device, Renderer* renderer) {
  if (!raster) return;
  if (!composition.textRuns() || composition.textRuns()->empty()) {
    // The new composition shows no text: the old atlas refers to the old
    // composition's runs.
    renderer->SetTextProvider(nullptr);
    atlas.reset();
    return;
  }
  auto next = std::make_unique<TextAtlas>(device, raster.get(), composition.textRuns());
  renderer->SetTextProvider(next.get());
  atlas = std::move(next);
}

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
