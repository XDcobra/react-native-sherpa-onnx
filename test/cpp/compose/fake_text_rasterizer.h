#pragma once

// A deterministic text engine for host tests of the text stage: every UTF-16
// code unit is a cell `0.5 * size` wide, a line is `1.2 * size` high, and lines
// break at spaces when the next word would pass the wrap width (a word wider
// than the line stays whole). Render fills the layers with flat colours so the
// tests can tell them apart.

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "compose/text/TextRaster.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {
namespace test {

class FakeTextRasterizer : public TextRasterizer {
 public:
  int layoutCalls = 0;
  int renderCalls = 0;
  bool failLayout = false;

  Status Layout(const TextRequest& r, TextLayout* out) override {
    ++layoutCalls;
    if (failLayout) return Status::Fail(kErrInvalidArgument, "font file unreadable");
    const double cell = 0.5 * r.sizePx;
    const double lineH = 1.2 * r.sizePx;
    const double pad = r.hasBox ? r.boxPadPx : 0.0;
    const double wrap = std::max(cell, r.maxWidthPx - 2 * pad);
    // Greedy line breaking on spaces.
    struct L {
      int start, end;
    };
    std::vector<L> lines;
    int n = static_cast<int>(r.text.size());
    int i = 0;
    while (i < n) {
      int start = i;
      int end = i;  // exclusive, trimmed
      int j = i;
      while (j < n) {
        int k = j;
        while (k < n && r.text[static_cast<size_t>(k)] != u' ' &&
               r.text[static_cast<size_t>(k)] != u'\n') {
          ++k;
        }
        const double w = (k - start) * cell;
        if (j != start && w > wrap) break;
        end = k;
        j = k;
        if (j < n && r.text[static_cast<size_t>(j)] == u'\n') break;
        while (j < n && r.text[static_cast<size_t>(j)] == u' ') ++j;
      }
      lines.push_back({start, end});
      i = j;
      if (i < n && r.text[static_cast<size_t>(i)] == u'\n') ++i;
      if (end == start && j == start) ++i;
    }
    double maxW = 0;
    for (const L& l : lines) maxW = std::max(maxW, (l.end - l.start) * cell);
    const double blockW = std::ceil(maxW) + 2 * pad;
    const double blockH = std::ceil(lines.size() * lineH) + 2 * pad;
    out->width = static_cast<int>(blockW) + 2 * r.bleedPx;
    out->height = static_cast<int>(blockH) + 2 * r.bleedPx;
    out->block = {static_cast<double>(r.bleedPx), static_cast<double>(r.bleedPx), blockW, blockH};
    out->lines.clear();
    out->wordRects.assign(r.words.size(), {});
    out->rtl = false;
    for (size_t li = 0; li < lines.size(); ++li) {
      const L& l = lines[li];
      const double w = (l.end - l.start) * cell;
      double x = r.bleedPx + pad;
      if (r.align == Align::Center) x += (std::ceil(maxW) - w) / 2;
      if (r.align == Align::Right) x += std::ceil(maxW) - w;
      LineInfo info;
      info.start = l.start;
      info.end = l.end;
      info.x = x;
      info.y = r.bleedPx + pad + static_cast<double>(li) * lineH;
      info.w = w;
      info.h = lineH;
      info.baseline = info.y + lineH * 0.8;
      out->lines.push_back(info);
      for (size_t wi = 0; wi < r.words.size(); ++wi) {
        const int s = std::max(r.words[wi].first, l.start);
        const int e = std::min(r.words[wi].second, l.end);
        if (e > s) {
          out->wordRects[wi].push_back(
              {x + (s - l.start) * cell, info.y, (e - s) * cell, lineH});
        }
      }
    }
    return Status::Ok();
  }

  Status Render(const TextRequest& r, TextLayout* layout, TextLayers* layers) override {
    ++renderCalls;
    Status st = Layout(r, layout);
    if (!st.ok) return st;
    --layoutCalls;
    const size_t bytes = static_cast<size_t>(layout->width) * layout->height * 4;
    auto fill = [&](TextLayer l, uint8_t v) {
      layers->layer[static_cast<int>(l)].assign(bytes, v);
    };
    fill(TextLayer::Text, 0x40);
    if (SeparateBox(r)) fill(TextLayer::Back, 0x20);
    if (r.hasHighlightBox) fill(TextLayer::WordBox, 0x60);
    if (r.hasHighlightColor) fill(TextLayer::Highlight, 0x80);
    return Status::Ok();
  }
};

}  // namespace test
}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
