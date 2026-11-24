#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "VideoTypes.h"
#include "compose/Scene.h"
#include "compose/text/TextSpec.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

/**
 * What a text engine is asked to lay out and draw: a `TextSpec` resolved to
 * pixels of one canvas. Every length is in canvas pixels.
 */
struct TextRequest {
  std::u16string text;
  std::string family;
  std::string file;
  int weight = 400;
  bool italic = false;
  double sizePx = 16;
  Align align = Align::Center;
  /** Widest outer block (box included). */
  double maxWidthPx = 1000;
  Rgba fill{1, 1, 1, 1};
  double strokePx = 0;
  Rgba stroke{0, 0, 0, 1};
  bool hasShadow = false;
  double shadowDx = 0;
  double shadowDy = 0;
  double shadowBlur = 0;
  Rgba shadow{0, 0, 0, 1};
  /** The caption box; the text sits inside `boxPadPx` on every side. */
  bool hasBox = false;
  Rgba box{0, 0, 0, 0.6};
  double boxPadPx = 0;
  double boxRadiusPx = 0;
  /** UTF-16 ranges of the words that can be highlighted. */
  std::vector<std::pair<int, int>> words;
  /** Highlight: the text colour of the active word, and/or a box behind it. */
  bool hasHighlightColor = false;
  Rgba highlightColor{1, 1, 1, 1};
  bool hasHighlightBox = false;
  Rgba highlightBoxColor{0, 0, 0, 1};
  double highlightPadPx = 0;
  double highlightRadiusPx = 0;
  /**
   * Transparent pixels around the outer block in every layer, so strokes,
   * shadows and highlight boxes are not cut off. The block's outer rectangle
   * starts at (`bleedPx`, `bleedPx`) in the layers.
   */
  int bleedPx = 0;
};

struct LineInfo {
  /** UTF-16 range of the line. */
  int start = 0;
  int end = 0;
  /** The line's box in the layer's pixels (x is where the ink starts). */
  double x = 0;
  double y = 0;
  double w = 0;
  double h = 0;
  double baseline = 0;
};

/** Geometry the engine reports; all in the layers' pixels (origin top-left). */
struct TextLayout {
  /** Size of every layer (the outer block plus the bleed on each side). */
  int width = 0;
  int height = 0;
  /** The outer block: the box, or the text block without one. */
  RectD block;
  std::vector<LineInfo> lines;
  /** Per word, the rectangles its glyphs cover (one per line it spans). */
  std::vector<std::vector<RectD>> wordRects;
  bool rtl = false;
};

/** Premultiplied RGBA8 bitmaps of one text, all `width` x `height` of its layout. */
enum class TextLayer : int {
  /** The caption box (only when a highlight box needs it apart from the text). */
  Back = 0,
  /** The highlight boxes of every word (cropped to the active word). */
  WordBox = 1,
  /** Shadow, stroke and fill in the normal colour (with the caption box when `Back` is unused). */
  Text = 2,
  /** Every word in the highlight colour, with the stroke (cropped to the active word). */
  Highlight = 3,
};
constexpr int kTextLayerCount = 4;

/** The caption box is its own layer when a highlight box has to sit between it and the text. */
inline bool SeparateBox(const TextRequest& r) { return r.hasBox && r.hasHighlightBox; }

struct TextLayers {
  std::vector<uint8_t> layer[kTextLayerCount];
  size_t bytes() const {
    size_t n = 0;
    for (const auto& l : layer) n += l.size();
    return n;
  }
};

/**
 * The platform's text engine: CoreText on Apple, `StaticLayout` on Android.
 * `Layout` measures (no bitmaps), `Render` draws; both give the same geometry
 * for one request. Both are called from the compositor's threads, never from
 * JS; an implementation must be safe to call from any one thread at a time.
 */
class TextRasterizer {
 public:
  virtual ~TextRasterizer() = default;
  virtual Status Layout(const TextRequest& request, TextLayout* layout) = 0;
  virtual Status Render(const TextRequest& request, TextLayout* layout, TextLayers* layers) = 0;
};

/**
 * Resolves `spec` for a canvas of `canvasW` x `canvasH`. The size is a fraction
 * of the short side times `scale`; the maximum width is a fraction of the
 * frame width times `scale`. `opacity` is not in the request: the draws carry
 * it.
 */
TextRequest BuildTextRequest(const TextSpec& spec, int canvasW, int canvasH);

/**
 * Transparent border the layers need: the stroke, the shadow's reach and the
 * highlight box padding beyond the block. Computed from the request; engines
 * place the block at (`bleedPx`, `bleedPx`).
 */
int ComputeBleedPx(const TextRequest& r);

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
