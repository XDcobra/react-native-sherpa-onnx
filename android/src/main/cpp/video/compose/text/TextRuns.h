#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "VideoTypes.h"
#include "compose/Scene.h"
#include "compose/text/TextRaster.h"
#include "compose/text/TextSpec.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

/**
 * One text of a composition after layout on its canvas: the resolved request,
 * the engine's geometry and where the layers land on the canvas. The bitmaps
 * are not here; `TextAtlas` makes them when a frame first shows the text.
 */
struct TextRun {
  TextSpec spec;
  TextRequest request;
  TextLayout layout;
  /** Canvas pixel of the layers' top-left corner (can be negative). */
  int originX = 0;
  int originY = 0;
  /** Runs with the same key make the same bitmaps (position not included). */
  std::string cacheKey;
  /** Layers are separate bitmaps: Back + Text (a highlight box needs the caption box apart). */
  bool separateBox = false;
};

using TextRunList = std::vector<TextRun>;

/** Largest font size, one bitmap side and bitmap area (pixels) a text may take. */
constexpr double kMaxTextSizePx = 4096.0;
constexpr int kMaxTextBitmapSide = 4096;
constexpr long long kMaxTextBitmapPixels = 8LL * 1024 * 1024;

/**
 * Lays out every text for a canvas: sizes by the frame's short side, the block
 * placed by position and anchor on whole pixels so the layers draw 1:1.
 * Fails with the engine's status (`VIDEO_INVALID_ARGUMENT` for a font file that
 * cannot be read) and with `VIDEO_INVALID_ARGUMENT` for a text whose font size
 * (`size * short side * scale`) is above `kMaxTextSizePx` or whose bitmap passes
 * `kMaxTextBitmapSide` / `kMaxTextBitmapPixels`, before anything is rendered.
 */
Status PrepareTextRuns(const std::vector<TextSpec>& specs, int canvasW, int canvasH,
                       TextRasterizer* rasterizer, TextRunList* out);

/** Source rectangles (layer pixels) that draw `word` of `run` in the highlight colour. */
std::vector<RectD> HighlightTextCrops(const TextRun& run, int word);
/** Source rectangles that draw the highlight box behind `word`. */
std::vector<RectD> HighlightBoxCrops(const TextRun& run, int word);

/** What the cache key of a request is made of (tests). */
std::string TextCacheKey(const TextRequest& r);

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
