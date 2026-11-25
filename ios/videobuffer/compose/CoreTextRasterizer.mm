#import "CoreTextRasterizer.h"

#import <CoreFoundation/CoreFoundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

namespace {

/** Releases a CoreFoundation object at scope end. */
template <typename T>
class Cf {
 public:
  Cf() = default;
  explicit Cf(T ref) : ref_(ref) {}
  ~Cf() { reset(); }
  Cf(const Cf&) = delete;
  Cf& operator=(const Cf&) = delete;
  Cf(Cf&& o) noexcept : ref_(o.ref_) { o.ref_ = nullptr; }
  Cf& operator=(Cf&& o) noexcept {
    if (this != &o) {
      reset();
      ref_ = o.ref_;
      o.ref_ = nullptr;
    }
    return *this;
  }
  T get() const { return ref_; }
  explicit operator bool() const { return ref_ != nullptr; }
  void reset(T ref = nullptr) {
    if (ref_) CFRelease(ref_);
    ref_ = ref;
  }

 private:
  T ref_ = nullptr;
};

/** CSS weight 100..900 as the font weight trait (-1..1), the values UIKit uses. */
CGFloat WeightTrait(int weight) {
  static const CGFloat kTable[9] = {-0.8, -0.6, -0.4, 0.0, 0.23, 0.3, 0.4, 0.56, 0.62};
  const int i = std::min(8, std::max(0, weight / 100 - 1));
  return kTable[i];
}

Cf<CTFontRef> MakeFont(const TextRequest& r, Status* status) {
  const CGFloat size = static_cast<CGFloat>(r.sizePx);
  if (!r.file.empty()) {
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:r.file.c_str()]];
    Cf<CFArrayRef> descs(CTFontManagerCreateFontDescriptorsFromURL((__bridge CFURLRef)url));
    if (!descs || CFArrayGetCount(descs.get()) == 0) {
      *status = Status::Fail(kErrInvalidArgument, "the font file cannot be read: " + r.file);
      return {};
    }
    CTFontDescriptorRef d = (CTFontDescriptorRef)CFArrayGetValueAtIndex(descs.get(), 0);
    return Cf<CTFontRef>(CTFontCreateWithFontDescriptor(d, size, nullptr));
  }
  NSMutableDictionary* traits = [NSMutableDictionary dictionary];
  traits[(__bridge id)kCTFontWeightTrait] = @(WeightTrait(r.weight));
  if (r.italic) {
    traits[(__bridge id)kCTFontSymbolicTrait] = @(kCTFontItalicTrait);
  }
  if (r.family.empty()) {
    // The system font at the asked weight.
    Cf<CTFontRef> base(CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, size, nullptr));
    if (!base) {
      base.reset(CTFontCreateWithName(CFSTR("Helvetica"), size, nullptr));
    }
    Cf<CTFontDescriptorRef> bd(CTFontCopyFontDescriptor(base.get()));
    NSDictionary* attrs = @{(__bridge id)kCTFontTraitsAttribute : traits};
    Cf<CTFontDescriptorRef> d(
        CTFontDescriptorCreateCopyWithAttributes(bd.get(), (__bridge CFDictionaryRef)attrs));
    return Cf<CTFontRef>(CTFontCreateWithFontDescriptor(d ? d.get() : bd.get(), size, nullptr));
  }
  NSDictionary* attrs = @{
    (__bridge id)kCTFontFamilyNameAttribute : [NSString stringWithUTF8String:r.family.c_str()],
    (__bridge id)kCTFontTraitsAttribute : traits,
  };
  Cf<CTFontDescriptorRef> d(CTFontDescriptorCreateWithAttributes((__bridge CFDictionaryRef)attrs));
  return Cf<CTFontRef>(CTFontCreateWithFontDescriptor(d.get(), size, nullptr));
}

struct Line {
  Cf<CTLineRef> line;
  CFIndex start = 0;
  CFIndex count = 0;
  double width = 0;  // visible, without trailing white space
  double ascent = 0;
  double height = 0;
  // Filled when the block is laid out.
  double x = 0;
  double y = 0;
};

struct Laid {
  Cf<CTFontRef> font;
  Cf<CTTypesetterRef> typesetter;
  std::vector<Line> lines;
  double maxWidth = 0;
  double blockW = 0;
  double blockH = 0;
  double pad = 0;
};

Status Lay(const TextRequest& r, Laid* out) {
  Status st;
  out->font = MakeFont(r, &st);
  if (!out->font) {
    return st.ok ? Status::Fail(kErrInvalidArgument, "no font") : st;
  }
  NSString* s = [NSString stringWithCharacters:reinterpret_cast<const unichar*>(r.text.data())
                                        length:r.text.size()];
  NSDictionary* attrs = @{
    (__bridge id)kCTFontAttributeName : (__bridge id)out->font.get(),
    (__bridge id)kCTForegroundColorFromContextAttributeName : @YES,
  };
  NSAttributedString* as = [[NSAttributedString alloc] initWithString:s attributes:attrs];
  out->typesetter.reset(CTTypesetterCreateWithAttributedString((__bridge CFAttributedStringRef)as));
  if (!out->typesetter) return Status::Fail(kErrInvalidArgument, "the text cannot be typeset");

  const double pad = r.hasBox ? r.boxPadPx : 0.0;
  out->pad = pad;
  const double wrap = std::max(r.sizePx, r.maxWidthPx - 2.0 * pad);
  const double fontAsc = CTFontGetAscent(out->font.get());
  const double fontDesc = CTFontGetDescent(out->font.get());
  const double fontLead = CTFontGetLeading(out->font.get());

  const CFIndex n = static_cast<CFIndex>(r.text.size());
  CFIndex start = 0;
  double y = 0;
  double maxW = 0;
  while (start < n) {
    CFIndex count = CTTypesetterSuggestLineBreak(out->typesetter.get(), start, wrap);
    if (count <= 0) count = 1;
    Line l;
    l.start = start;
    l.count = count;
    l.line.reset(CTTypesetterCreateLine(out->typesetter.get(), CFRangeMake(start, count)));
    if (!l.line) return Status::Fail(kErrInvalidArgument, "the text cannot be typeset");
    CGFloat asc = 0;
    CGFloat desc = 0;
    CGFloat lead = 0;
    const double w = CTLineGetTypographicBounds(l.line.get(), &asc, &desc, &lead);
    l.width = std::max(0.0, w - CTLineGetTrailingWhitespaceWidth(l.line.get()));
    l.ascent = std::max<double>(asc, fontAsc);
    const double descent = std::max<double>(desc, fontDesc);
    l.height = l.ascent + descent + fontLead;
    l.y = y;
    y += l.height;
    maxW = std::max(maxW, l.width);
    out->lines.push_back(std::move(l));
    start += count;
  }
  out->maxWidth = std::ceil(maxW);
  out->blockW = std::ceil(maxW + 2.0 * pad);
  out->blockH = std::ceil(y + 2.0 * pad);
  for (Line& l : out->lines) {
    double dx = 0;
    if (r.align == Align::Center) dx = (out->maxWidth - l.width) / 2.0;
    if (r.align == Align::Right) dx = out->maxWidth - l.width;
    l.x = r.bleedPx + pad + dx;
    l.y += r.bleedPx + pad;
  }
  return Status::Ok();
}

void FillLayout(const TextRequest& r, const Laid& laid, TextLayout* layout) {
  const int bleed = r.bleedPx;
  layout->width = static_cast<int>(laid.blockW) + 2 * bleed;
  layout->height = static_cast<int>(laid.blockH) + 2 * bleed;
  layout->block = {static_cast<double>(bleed), static_cast<double>(bleed), laid.blockW,
                   laid.blockH};
  layout->lines.clear();
  layout->wordRects.assign(r.words.size(), {});
  layout->rtl = false;
  for (const Line& l : laid.lines) {
    LineInfo info;
    info.start = static_cast<int>(l.start);
    info.end = static_cast<int>(l.start + l.count);
    info.x = l.x;
    info.y = l.y;
    info.w = l.width;
    info.h = l.height;
    info.baseline = l.y + l.ascent;
    layout->lines.push_back(info);
    CFArrayRef runs = CTLineGetGlyphRuns(l.line.get());
    if (runs && CFArrayGetCount(runs) > 0 && l.start == 0) {
      CTRunRef run = (CTRunRef)CFArrayGetValueAtIndex(runs, 0);
      layout->rtl = (CTRunGetStatus(run) & kCTRunStatusRightToLeft) != 0;
    }
    for (size_t w = 0; w < r.words.size(); ++w) {
      const CFIndex s = std::max<CFIndex>(r.words[w].first, l.start);
      const CFIndex e = std::min<CFIndex>(r.words[w].second, l.start + l.count);
      if (e <= s) continue;
      const double x0 = CTLineGetOffsetForStringIndex(l.line.get(), s, nullptr);
      const double x1 = CTLineGetOffsetForStringIndex(l.line.get(), e, nullptr);
      const double lo = std::min(x0, x1);
      const double hi = std::max(x0, x1);
      layout->wordRects[w].push_back({l.x + lo, l.y, hi - lo, l.height});
    }
  }
}

CGColorRef MakeColor(CGColorSpaceRef cs, const Rgba& c) {
  const CGFloat comps[4] = {static_cast<CGFloat>(c.r), static_cast<CGFloat>(c.g),
                            static_cast<CGFloat>(c.b), static_cast<CGFloat>(c.a)};
  return CGColorCreate(cs, comps);
}

void AddRoundRect(CGContextRef ctx, CGRect rect, double radius) {
  const double r = std::max(0.0, std::min({radius, rect.size.width / 2.0, rect.size.height / 2.0}));
  if (r <= 0) {
    CGContextAddRect(ctx, rect);
    return;
  }
  Cf<CGPathRef> path(CGPathCreateWithRoundedRect(rect, r, r, nullptr));
  CGContextAddPath(ctx, path.get());
}

void DrawLines(CGContextRef ctx, const Laid& laid, CGTextDrawingMode mode) {
  CGContextSetTextDrawingMode(ctx, mode);
  for (const Line& l : laid.lines) {
    CGContextSetTextPosition(ctx, l.x, l.y + l.ascent);
    CTLineDraw(l.line.get(), ctx);
  }
}

/** Stroke (outside the glyph) then fill, one shadow for the group. */
void PaintText(CGContextRef ctx, CGColorSpaceRef cs, const Laid& laid, const Rgba& fill,
               double strokePx, const Rgba& stroke, const TextRequest* shadowOf) {
  const bool shadow = shadowOf != nullptr;
  if (shadow) {
    Cf<CGColorRef> sc(MakeColor(cs, shadowOf->shadow));
    // Shadow offsets live in the base space (y up), not the flipped CTM.
    // CoreGraphics blur is about twice the Gaussian's sigma.
    CGContextSetShadowWithColor(ctx, CGSizeMake(shadowOf->shadowDx, -shadowOf->shadowDy),
                                std::max(0.0, shadowOf->shadowBlur * 2.0), sc.get());
    CGContextBeginTransparencyLayer(ctx, nullptr);
  }
  if (strokePx > 0) {
    Cf<CGColorRef> sc(MakeColor(cs, stroke));
    CGContextSetStrokeColorWithColor(ctx, sc.get());
    CGContextSetLineWidth(ctx, strokePx * 2.0);
    CGContextSetLineJoin(ctx, kCGLineJoinRound);
    CGContextSetLineCap(ctx, kCGLineCapRound);
    DrawLines(ctx, laid, kCGTextStroke);
  }
  Cf<CGColorRef> fc(MakeColor(cs, fill));
  CGContextSetFillColorWithColor(ctx, fc.get());
  DrawLines(ctx, laid, kCGTextFill);
  if (shadow) {
    CGContextEndTransparencyLayer(ctx);
  }
}

class CoreTextRasterizer : public TextRasterizer {
 public:
  Status Layout(const TextRequest& request, TextLayout* layout) override {
    @autoreleasepool {
      Laid laid;
      Status st = Lay(request, &laid);
      if (!st.ok) return st;
      FillLayout(request, laid, layout);
      return Status::Ok();
    }
  }

  Status Render(const TextRequest& r, TextLayout* layout, TextLayers* layers) override {
    @autoreleasepool {
      Laid laid;
      Status st = Lay(r, &laid);
      if (!st.ok) return st;
      FillLayout(r, laid, layout);
      const int w = layout->width;
      const int h = layout->height;
      if (w <= 0 || h <= 0 || static_cast<int64_t>(w) * h > 64 * 1024 * 1024) {
        return Status::Fail(kErrInvalidArgument, "the text block is too large");
      }
      Cf<CGColorSpaceRef> cs(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
      const CGRect block = CGRectMake(layout->block.x, layout->block.y, layout->block.w,
                                      layout->block.h);

      auto layer = [&](TextLayer which, const std::function<void(CGContextRef)>& draw) -> Status {
        std::vector<uint8_t>& px = layers->layer[static_cast<int>(which)];
        px.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
        Cf<CGContextRef> ctx(CGBitmapContextCreate(px.data(), static_cast<size_t>(w),
                                                   static_cast<size_t>(h), 8,
                                                   static_cast<size_t>(w) * 4, cs.get(),
                                                   kCGImageAlphaPremultipliedLast));
        if (!ctx) return Status::Fail(kErrComposeTextFailed, "no bitmap context");
        CGContextSetShouldAntialias(ctx.get(), true);
        CGContextSetAllowsFontSmoothing(ctx.get(), false);
        CGContextSetShouldSmoothFonts(ctx.get(), false);
        CGContextSetAllowsFontSubpixelPositioning(ctx.get(), true);
        CGContextSetShouldSubpixelPositionFonts(ctx.get(), true);
        CGContextTranslateCTM(ctx.get(), 0, h);
        CGContextScaleCTM(ctx.get(), 1, -1);
        CGContextSetTextMatrix(ctx.get(), CGAffineTransformMakeScale(1, -1));
        draw(ctx.get());
        return Status::Ok();
      };
      auto drawBox = [&](CGContextRef ctx) {
        Cf<CGColorRef> c(MakeColor(cs.get(), r.box));
        CGContextSetFillColorWithColor(ctx, c.get());
        AddRoundRect(ctx, block, r.boxRadiusPx);
        CGContextFillPath(ctx);
      };

      if (SeparateBox(r)) {
        st = layer(TextLayer::Back, drawBox);
        if (!st.ok) return st;
      }
      if (r.hasHighlightBox) {
        st = layer(TextLayer::WordBox, [&](CGContextRef ctx) {
          Cf<CGColorRef> c(MakeColor(cs.get(), r.highlightBoxColor));
          CGContextSetFillColorWithColor(ctx, c.get());
          for (const auto& rects : layout->wordRects) {
            for (const RectD& wr : rects) {
              const double p = r.highlightPadPx;
              AddRoundRect(ctx, CGRectMake(wr.x - p, wr.y - p, wr.w + 2 * p, wr.h + 2 * p),
                           r.highlightRadiusPx);
              CGContextFillPath(ctx);
            }
          }
        });
        if (!st.ok) return st;
      }
      st = layer(TextLayer::Text, [&](CGContextRef ctx) {
        if (r.hasBox && !SeparateBox(r)) drawBox(ctx);
        PaintText(ctx, cs.get(), laid, r.fill, r.strokePx, r.stroke, r.hasShadow ? &r : nullptr);
      });
      if (!st.ok) return st;
      if (r.hasHighlightColor) {
        st = layer(TextLayer::Highlight, [&](CGContextRef ctx) {
          PaintText(ctx, cs.get(), laid, r.highlightColor, r.strokePx, r.stroke, nullptr);
        });
        if (!st.ok) return st;
      }
      return Status::Ok();
    }
  }
};

}  // namespace

std::unique_ptr<TextRasterizer> CreateCoreTextRasterizer() {
  return std::make_unique<CoreTextRasterizer>();
}

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
