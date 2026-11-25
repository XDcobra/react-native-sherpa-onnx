#include "compose/text/TextRuns.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

namespace {

void AppendNum(std::string* s, double v) {
  char buf[40];
  std::snprintf(buf, sizeof(buf), "%.4f|", v);
  *s += buf;
}

void AppendColor(std::string* s, const Rgba& c) {
  AppendNum(s, c.r);
  AppendNum(s, c.g);
  AppendNum(s, c.b);
  AppendNum(s, c.a);
}

Rgba WithOpacity(Rgba c, double opacity) {
  c.a *= opacity;
  return c;
}

}  // namespace

TextRequest BuildTextRequest(const TextSpec& spec, int canvasW, int canvasH) {
  TextRequest r;
  r.text = spec.text16;
  r.family = spec.style.fontFamily;
  r.file = spec.style.fontFile;
  r.weight = spec.style.weight;
  r.italic = spec.style.italic;
  const double shortSide = static_cast<double>(std::min(canvasW, canvasH));
  r.sizePx = std::max(1.0, spec.style.size * shortSide * spec.scale);
  r.align = spec.style.align;
  r.maxWidthPx = std::max(1.0, spec.maxWidth * canvasW * spec.scale);
  r.fill = spec.style.color;
  if (spec.style.stroke) {
    r.strokePx = spec.style.stroke->width * r.sizePx;
    r.stroke = spec.style.stroke->color;
  }
  if (spec.style.shadow) {
    r.hasShadow = true;
    r.shadowDx = spec.style.shadow->dx * r.sizePx;
    r.shadowDy = spec.style.shadow->dy * r.sizePx;
    r.shadowBlur = spec.style.shadow->blur * r.sizePx;
    r.shadow = spec.style.shadow->color;
  }
  if (spec.style.box) {
    r.hasBox = true;
    r.box = spec.style.box->color;
    r.boxPadPx = spec.style.box->padding * r.sizePx;
    r.boxRadiusPx = spec.style.box->radius * r.sizePx;
  }
  for (const WordSpec& w : spec.words) {
    r.words.emplace_back(w.start, w.end);
  }
  if (spec.highlight) {
    if (spec.highlight->color) {
      r.hasHighlightColor = true;
      r.highlightColor = *spec.highlight->color;
    }
    if (spec.highlight->box) {
      r.hasHighlightBox = true;
      r.highlightBoxColor = spec.highlight->box->color;
      r.highlightPadPx = spec.highlight->box->padding * r.sizePx;
      r.highlightRadiusPx = spec.highlight->box->radius * r.sizePx;
    }
  }
  r.bleedPx = ComputeBleedPx(r);
  return r;
}

int ComputeBleedPx(const TextRequest& r) {
  double bleed = r.strokePx;
  if (r.hasShadow) {
    // The Gaussian reaches about 3 sigma.
    bleed = std::max(bleed, r.strokePx + std::max(std::fabs(r.shadowDx), std::fabs(r.shadowDy)) +
                                3.0 * r.shadowBlur);
  }
  if (r.hasHighlightBox) {
    bleed = std::max(bleed, r.highlightPadPx - (r.hasBox ? r.boxPadPx : 0.0));
  }
  return static_cast<int>(std::ceil(std::max(0.0, bleed))) + 2;
}

std::string TextCacheKey(const TextRequest& r) {
  std::string k;
  k.reserve(r.text.size() * 2 + 256);
  for (char16_t c : r.text) {
    k.push_back(static_cast<char>(c & 0xFF));
    k.push_back(static_cast<char>(c >> 8));
  }
  k += '|';
  k += r.family + '|' + r.file + '|';
  AppendNum(&k, r.weight);
  AppendNum(&k, r.italic ? 1 : 0);
  AppendNum(&k, r.sizePx);
  AppendNum(&k, static_cast<double>(static_cast<int>(r.align)));
  AppendNum(&k, r.maxWidthPx);
  AppendColor(&k, r.fill);
  AppendNum(&k, r.strokePx);
  AppendColor(&k, r.stroke);
  AppendNum(&k, r.hasShadow ? 1 : 0);
  AppendNum(&k, r.shadowDx);
  AppendNum(&k, r.shadowDy);
  AppendNum(&k, r.shadowBlur);
  AppendColor(&k, r.shadow);
  AppendNum(&k, r.hasBox ? 1 : 0);
  AppendColor(&k, r.box);
  AppendNum(&k, r.boxPadPx);
  AppendNum(&k, r.boxRadiusPx);
  for (const auto& w : r.words) {
    AppendNum(&k, w.first);
    AppendNum(&k, w.second);
  }
  AppendNum(&k, r.hasHighlightColor ? 1 : 0);
  AppendColor(&k, r.highlightColor);
  AppendNum(&k, r.hasHighlightBox ? 1 : 0);
  AppendColor(&k, r.highlightBoxColor);
  AppendNum(&k, r.highlightPadPx);
  AppendNum(&k, r.highlightRadiusPx);
  AppendNum(&k, r.bleedPx);
  return k;
}

Status PrepareTextRuns(const std::vector<TextSpec>& specs, int canvasW, int canvasH,
                       TextRasterizer* rasterizer, TextRunList* out) {
  out->clear();
  if (specs.empty()) return Status::Ok();
  if (rasterizer == nullptr) {
    return Status::Fail(kErrInvalidArgument, "texts need a text rasteriser");
  }
  for (size_t i = 0; i < specs.size(); ++i) {
    TextRun run;
    run.spec = specs[i];
    run.request = BuildTextRequest(specs[i], canvasW, canvasH);
    // The spec's opacity multiplies every colour's alpha through the draw
    // (`Draw::opacity`), not through the bitmaps, so one bitmap set serves
    // texts that differ only in opacity.
    run.separateBox = SeparateBox(run.request);
    if (run.request.sizePx > kMaxTextSizePx) {
      return Status::Fail(kErrInvalidArgument,
                          "texts[" + std::to_string(i) + "]: the font size is " +
                              std::to_string(static_cast<long long>(run.request.sizePx)) +
                              " px (style.size * the canvas' short side * scale), above the " +
                              std::to_string(static_cast<int>(kMaxTextSizePx)) + " px limit");
    }
    Status st = rasterizer->Layout(run.request, &run.layout);
    if (!st.ok) {
      return Status::Fail(st.errorCode.c_str(),
                          "texts[" + std::to_string(i) + "]: " + st.errorMessage);
    }
    if (run.layout.width <= 0 || run.layout.height <= 0) {
      return Status::Fail(kErrInvalidArgument,
                          "texts[" + std::to_string(i) + "]: the text has no size");
    }
    if (run.layout.width > kMaxTextBitmapSide || run.layout.height > kMaxTextBitmapSide ||
        static_cast<long long>(run.layout.width) * run.layout.height > kMaxTextBitmapPixels) {
      return Status::Fail(kErrInvalidArgument,
                          "texts[" + std::to_string(i) + "]: the text is " +
                              std::to_string(run.layout.width) + " x " +
                              std::to_string(run.layout.height) + " px, above the " +
                              std::to_string(kMaxTextBitmapSide) + " px side / " +
                              std::to_string(kMaxTextBitmapPixels) +
                              " px area limit (a smaller size or scale, or a narrower maxWidth)");
    }
    if (run.layout.wordRects.size() != run.request.words.size()) {
      return Status::Fail(kErrInvalidState, "texts[" + std::to_string(i) +
                                            "]: the engine reported the wrong number of words");
    }
    const double bw = run.layout.block.w;
    const double bh = run.layout.block.h;
    const int x0 = static_cast<int>(
        std::lround(run.spec.posX * canvasW - run.spec.anchorX * bw));
    const int y0 = static_cast<int>(
        std::lround(run.spec.posY * canvasH - run.spec.anchorY * bh));
    run.originX = x0 - static_cast<int>(std::lround(run.layout.block.x));
    run.originY = y0 - static_cast<int>(std::lround(run.layout.block.y));
    run.cacheKey = TextCacheKey(run.request);
    out->push_back(std::move(run));
  }
  return Status::Ok();
}

namespace {

RectD Clamp(RectD r, const TextLayout& l) {
  const double x0 = std::max(0.0, r.x);
  const double y0 = std::max(0.0, r.y);
  const double x1 = std::min<double>(l.width, r.x + r.w);
  const double y1 = std::min<double>(l.height, r.y + r.h);
  return {x0, y0, std::max(0.0, x1 - x0), std::max(0.0, y1 - y0)};
}

}  // namespace

std::vector<RectD> HighlightTextCrops(const TextRun& run, int word) {
  std::vector<RectD> out;
  if (word < 0 || static_cast<size_t>(word) >= run.layout.wordRects.size()) return out;
  const TextRequest& q = run.request;
  const double ix = std::min(q.strokePx + 1.0, 0.12 * q.sizePx);
  const double iy = q.strokePx + 1.0;
  for (const RectD& r : run.layout.wordRects[static_cast<size_t>(word)]) {
    RectD c = Clamp({r.x - ix, r.y - iy, r.w + 2 * ix, r.h + 2 * iy}, run.layout);
    // Whole pixels, so the draw samples 1:1.
    const double x0 = std::floor(c.x);
    const double y0 = std::floor(c.y);
    const double x1 = std::ceil(c.x + c.w);
    const double y1 = std::ceil(c.y + c.h);
    if (x1 > x0 && y1 > y0) out.push_back({x0, y0, x1 - x0, y1 - y0});
  }
  return out;
}

std::vector<RectD> HighlightBoxCrops(const TextRun& run, int word) {
  std::vector<RectD> out;
  if (word < 0 || static_cast<size_t>(word) >= run.layout.wordRects.size()) return out;
  const double pad = run.request.highlightPadPx;
  for (const RectD& r : run.layout.wordRects[static_cast<size_t>(word)]) {
    RectD c = Clamp({r.x - pad - 1, r.y - pad - 1, r.w + 2 * pad + 2, r.h + 2 * pad + 2},
                    run.layout);
    const double x0 = std::floor(c.x);
    const double y0 = std::floor(c.y);
    const double x1 = std::ceil(c.x + c.w);
    const double y1 = std::ceil(c.y + c.h);
    if (x1 > x0 && y1 > y0) out.push_back({x0, y0, x1 - x0, y1 - y0});
  }
  return out;
}

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
