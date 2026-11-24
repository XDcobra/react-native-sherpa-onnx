#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "VideoTypes.h"
#include "compose/Scene.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

/**
 * E26: the description of burned-in text, as the API passes it
 * (`texts[]`). Sizes are fractions: `style.size` of the frame's short side;
 * stroke width, shadow offsets / blur and box padding / radius of the font
 * size; `position` and `maxWidth` of the frame. Colours are straight sRGB.
 * Nothing here is rasterised: the platform text engines (`TextRasterizer`)
 * lay it out and draw it.
 */

enum class Align { Left, Center, Right };

struct StrokeSpec {
  /** Thickness outside the glyph outline, of the font size. */
  double width = 0.08;
  Rgba color{0, 0, 0, 1};
};

struct ShadowSpec {
  double dx = 0;
  double dy = 0.06;
  /** Blur radius (standard deviation of the Gaussian), of the font size. */
  double blur = 0.05;
  Rgba color{0, 0, 0, 0.85};
};

struct BoxSpec {
  Rgba color{0, 0, 0, 0.62};
  /** Of the font size, on every side. */
  double padding = 0.4;
  double radius = 0.25;
};

struct TextStyleSpec {
  std::string fontFamily;
  /** Absolute path of a font file (the bridge resolved the `FileSource`). */
  std::string fontFile;
  /** CSS weight, 100..900. */
  int weight = 400;
  bool italic = false;
  /** Of the frame's short side. */
  double size = 0.05;
  Rgba color{1, 1, 1, 1};
  std::optional<StrokeSpec> stroke;
  std::optional<ShadowSpec> shadow;
  std::optional<BoxSpec> box;
  Align align = Align::Center;
};

/** One spoken / highlighted word, on the output timeline. */
struct WordSpec {
  int64_t fromUs = 0;
  int64_t toUs = 0;
  /** UTF-16 code unit range of the word in the text; resolved by `ParseTexts`. */
  int start = -1;
  int end = -1;
};

struct HighlightSpec {
  /** Text colour of the active word. */
  std::optional<Rgba> color;
  /** Box behind the active word. */
  std::optional<BoxSpec> box;
};

struct TextSpec {
  /** UTF-8 as parsed; `text16` is the same as the engines see it. */
  std::string text;
  std::u16string text16;
  int64_t fromUs = 0;
  int64_t toUs = 0;
  TextStyleSpec style;
  /** Fractions of the frame; the point `anchor` of the text block sits here. */
  double posX = 0.5;
  double posY = 0.85;
  /** Which point of the block sits at `position` (0..1 of the block). */
  double anchorX = 0.5;
  double anchorY = 0.5;
  /** Widest block, of the frame width (before `scale`). */
  double maxWidth = 0.9;
  /** Multiplies the size, the padding and the width. */
  double scale = 1.0;
  /** Multiplies the alpha of every colour of the text. */
  double opacity = 1.0;
  std::vector<WordSpec> words;
  std::optional<HighlightSpec> highlight;
};

/** `#rgb`, `#rgba`, `#rrggbb` or `#rrggbbaa`. */
bool ParseHexColor(const std::string& s, Rgba* out);

/** UTF-8 to UTF-16; false on malformed input. */
bool Utf8ToUtf16(const std::string& in, std::u16string* out);

/**
 * Parses and validates the JSON array of texts the bridge hands over. Words
 * map to the text's whitespace-separated words in order (one entry each) unless
 * every entry carries an explicit UTF-16 `start` / `end`. Fails with
 * `VIDEO_INVALID_ARGUMENT` naming the entry and the field.
 */
Result<std::vector<TextSpec>> ParseTexts(const std::string& json);

/**
 * Index of the word active at output time `tUs` (`fromUs <= t < toUs`; the
 * first one of an overlap), or -1.
 */
int ActiveWord(const TextSpec& spec, int64_t tUs);

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
