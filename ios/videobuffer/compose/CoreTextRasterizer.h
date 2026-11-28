#pragma once

#include <memory>

#include "compose/text/TextRaster.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

/**
 * The Apple text engine (E26): CoreText lays the text out (line breaking by
 * `CTTypesetter`, bidirectional reordering, font fallback and colour emoji
 * through the font cascade) and CoreGraphics draws the layers into sRGB
 * premultiplied bitmaps. Nothing here touches UIKit or AppKit, so the macOS
 * host tests run the same code as iOS.
 */
std::unique_ptr<TextRasterizer> CreateCoreTextRasterizer();

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
