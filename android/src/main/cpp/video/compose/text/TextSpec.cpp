#include "compose/text/TextSpec.h"

#include <algorithm>
#include <cmath>

#include "compose/text/MiniJson.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

namespace {

Status Bad(size_t index, const std::string& field, const std::string& what) {
  return Status::Fail(kErrInvalidArgument,
                      "texts[" + std::to_string(index) + "]." + field + ": " + what);
}

int HexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool IsSpace16(char16_t c) {
  return c == u' ' || c == u'\n' || c == u'\t' || c == u'\r' || c == 0x00A0 || c == 0x3000 ||
         c == 0x2028 || c == 0x2029 || (c >= 0x2000 && c <= 0x200A);
}

bool Num(const JsonValue* v, double* out) {
  if (v == nullptr || !v->isNumber()) return false;
  *out = v->number;
  return true;
}

/** Reads an optional number member; returns false (and the error) when it is the wrong type. */
bool OptNum(const JsonValue& obj, const char* key, double* out, bool* present) {
  const JsonValue* v = obj.find(key);
  *present = v != nullptr && !v->isNull();
  if (!*present) return true;
  return Num(v, out) && std::isfinite(*out);
}

Status ReadColor(const JsonValue* v, size_t i, const std::string& field, Rgba* out) {
  if (!v->isString() || !ParseHexColor(v->string, out)) {
    return Bad(i, field, "must be a colour string like \"#RRGGBB\" or \"#RRGGBBAA\"");
  }
  return Status::Ok();
}

Status ReadBox(const JsonValue& v, size_t i, const std::string& field, BoxSpec* box) {
  if (!v.isObject()) return Bad(i, field, "must be an object");
  if (const JsonValue* c = v.find("color")) {
    auto st = ReadColor(c, i, field + ".color", &box->color);
    if (!st.ok) return st;
  }
  double d = 0;
  bool has = false;
  if (!OptNum(v, "padding", &d, &has)) return Bad(i, field + ".padding", "must be a number");
  if (has) {
    if (d < 0 || d > 2) return Bad(i, field + ".padding", "must be 0..2 (of the font size)");
    box->padding = d;
  }
  if (!OptNum(v, "radius", &d, &has)) return Bad(i, field + ".radius", "must be a number");
  if (has) {
    if (d < 0 || d > 2) return Bad(i, field + ".radius", "must be 0..2 (of the font size)");
    box->radius = d;
  }
  return Status::Ok();
}

Status ReadStyle(const JsonValue& s, size_t i, TextStyleSpec* st) {
  if (!s.isObject()) return Bad(i, "style", "must be an object");
  double d = 0;
  bool has = false;
  if (const JsonValue* v = s.find("fontFamily")) {
    if (!v->isString()) return Bad(i, "style.fontFamily", "must be a string");
    st->fontFamily = v->string;
  }
  if (const JsonValue* v = s.find("fontFile")) {
    if (!v->isString()) return Bad(i, "style.fontFile", "must be a file path");
    st->fontFile = v->string;
  }
  if (!OptNum(s, "weight", &d, &has)) return Bad(i, "style.weight", "must be a number");
  if (has) {
    if (d < 100 || d > 900) return Bad(i, "style.weight", "must be 100..900");
    st->weight = static_cast<int>(std::lround(d / 100.0)) * 100;
  }
  if (const JsonValue* v = s.find("italic")) {
    if (!v->isBool()) return Bad(i, "style.italic", "must be a boolean");
    st->italic = v->boolean;
  }
  if (!OptNum(s, "size", &d, &has)) return Bad(i, "style.size", "must be a number");
  if (has) {
    if (!(d > 0 && d <= 1)) {
      return Bad(i, "style.size", "must be a fraction of the frame's short side, 0 < size <= 1");
    }
    st->size = d;
  }
  if (const JsonValue* v = s.find("color")) {
    auto r = ReadColor(v, i, "style.color", &st->color);
    if (!r.ok) return r;
  }
  if (const JsonValue* v = s.find("align")) {
    if (!v->isString()) return Bad(i, "style.align", "must be 'left', 'center' or 'right'");
    if (v->string == "left") st->align = Align::Left;
    else if (v->string == "center") st->align = Align::Center;
    else if (v->string == "right") st->align = Align::Right;
    else return Bad(i, "style.align", "must be 'left', 'center' or 'right'");
  }
  if (const JsonValue* v = s.find("stroke")) {
    if (!v->isNull()) {
      if (!v->isObject()) return Bad(i, "style.stroke", "must be an object");
      StrokeSpec stroke;
      if (!OptNum(*v, "width", &d, &has)) return Bad(i, "style.stroke.width", "must be a number");
      if (has) {
        if (d <= 0 || d > 1) return Bad(i, "style.stroke.width", "must be 0 < width <= 1 (of the font size)");
        stroke.width = d;
      }
      if (const JsonValue* c = v->find("color")) {
        auto r = ReadColor(c, i, "style.stroke.color", &stroke.color);
        if (!r.ok) return r;
      }
      st->stroke = stroke;
    }
  }
  if (const JsonValue* v = s.find("shadow")) {
    if (!v->isNull()) {
      if (!v->isObject()) return Bad(i, "style.shadow", "must be an object");
      ShadowSpec sh;
      if (!OptNum(*v, "dx", &d, &has)) return Bad(i, "style.shadow.dx", "must be a number");
      if (has) sh.dx = d;
      if (!OptNum(*v, "dy", &d, &has)) return Bad(i, "style.shadow.dy", "must be a number");
      if (has) sh.dy = d;
      if (!OptNum(*v, "blur", &d, &has)) return Bad(i, "style.shadow.blur", "must be a number");
      if (has) {
        if (d < 0 || d > 1) return Bad(i, "style.shadow.blur", "must be 0..1 (of the font size)");
        sh.blur = d;
      }
      if (std::fabs(sh.dx) > 1 || std::fabs(sh.dy) > 1) {
        return Bad(i, "style.shadow", "dx and dy must be within -1..1 (of the font size)");
      }
      if (const JsonValue* c = v->find("color")) {
        auto r = ReadColor(c, i, "style.shadow.color", &sh.color);
        if (!r.ok) return r;
      }
      st->shadow = sh;
    }
  }
  if (const JsonValue* v = s.find("box")) {
    if (!v->isNull()) {
      BoxSpec box;
      auto r = ReadBox(*v, i, "style.box", &box);
      if (!r.ok) return r;
      st->box = box;
    }
  }
  return Status::Ok();
}

bool ReadXy(const JsonValue* v, double* x, double* y) {
  if (v == nullptr || !v->isObject()) return false;
  double a = 0;
  double b = 0;
  if (!Num(v->find("x"), &a) || !Num(v->find("y"), &b)) return false;
  if (!std::isfinite(a) || !std::isfinite(b)) return false;
  *x = a;
  *y = b;
  return true;
}

/** UTF-16 ranges of the whitespace-separated words. */
std::vector<std::pair<int, int>> Tokens(const std::u16string& t) {
  std::vector<std::pair<int, int>> out;
  int n = static_cast<int>(t.size());
  int i = 0;
  while (i < n) {
    while (i < n && IsSpace16(t[static_cast<size_t>(i)])) ++i;
    if (i >= n) break;
    int j = i;
    while (j < n && !IsSpace16(t[static_cast<size_t>(j)])) ++j;
    out.emplace_back(i, j);
    i = j;
  }
  return out;
}

Status ReadWords(const JsonValue& arr, size_t i, TextSpec* spec) {
  if (!arr.isArray()) return Bad(i, "words", "must be an array");
  size_t withRange = 0;
  for (const JsonValue& w : arr.array) {
    if (!w.isObject()) return Bad(i, "words", "entries must be objects");
    WordSpec ws;
    double a = 0;
    double b = 0;
    if (!Num(w.find("fromUs"), &a) || !Num(w.find("toUs"), &b) || !std::isfinite(a) ||
        !std::isfinite(b)) {
      return Bad(i, "words", "entries need numeric fromUs and toUs");
    }
    if (b <= a) return Bad(i, "words", "needs fromUs < toUs");
    ws.fromUs = static_cast<int64_t>(a);
    ws.toUs = static_cast<int64_t>(b);
    const JsonValue* s = w.find("start");
    const JsonValue* e = w.find("end");
    if ((s != nullptr) != (e != nullptr)) {
      return Bad(i, "words", "start and end go together");
    }
    if (s != nullptr) {
      double sv = 0;
      double ev = 0;
      if (!Num(s, &sv) || !Num(e, &ev)) return Bad(i, "words", "start and end must be numbers");
      ++withRange;
      ws.start = static_cast<int>(sv);
      ws.end = static_cast<int>(ev);
      if (ws.start < 0 || ws.end <= ws.start ||
          static_cast<size_t>(ws.end) > spec->text16.size()) {
        return Bad(i, "words", "start / end must be a UTF-16 range inside the text");
      }
    }
    spec->words.push_back(ws);
  }
  if (withRange != 0 && withRange != spec->words.size()) {
    return Bad(i, "words", "give start / end on every word or on none");
  }
  if (withRange == 0 && !spec->words.empty()) {
    const auto toks = Tokens(spec->text16);
    if (toks.size() != spec->words.size()) {
      return Bad(i, "words",
                 "needs one entry per whitespace-separated word (" +
                     std::to_string(toks.size()) + " in the text, " +
                     std::to_string(spec->words.size()) + " given)");
    }
    for (size_t k = 0; k < toks.size(); ++k) {
      spec->words[k].start = toks[k].first;
      spec->words[k].end = toks[k].second;
    }
  }
  return Status::Ok();
}

}  // namespace

bool ParseHexColor(const std::string& s, Rgba* out) {
  if (s.size() < 2 || s[0] != '#') return false;
  const size_t n = s.size() - 1;
  int v[8];
  for (size_t i = 0; i < n; ++i) {
    if (i >= 8) return false;
    v[i] = HexVal(s[i + 1]);
    if (v[i] < 0) return false;
  }
  auto b2 = [&](int hi, int lo) { return (hi * 16 + lo) / 255.0; };
  if (n == 3 || n == 4) {
    out->r = b2(v[0], v[0]);
    out->g = b2(v[1], v[1]);
    out->b = b2(v[2], v[2]);
    out->a = n == 4 ? b2(v[3], v[3]) : 1.0;
    return true;
  }
  if (n == 6 || n == 8) {
    out->r = b2(v[0], v[1]);
    out->g = b2(v[2], v[3]);
    out->b = b2(v[4], v[5]);
    out->a = n == 8 ? b2(v[6], v[7]) : 1.0;
    return true;
  }
  return false;
}

bool Utf8ToUtf16(const std::string& in, std::u16string* out) {
  out->clear();
  size_t i = 0;
  const size_t n = in.size();
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    uint32_t cp = 0;
    int extra = 0;
    if (c < 0x80) {
      cp = c;
    } else if ((c >> 5) == 0x6) {
      cp = c & 0x1F;
      extra = 1;
    } else if ((c >> 4) == 0xE) {
      cp = c & 0x0F;
      extra = 2;
    } else if ((c >> 3) == 0x1E) {
      cp = c & 0x07;
      extra = 3;
    } else {
      return false;
    }
    if (extra > 0 && i + static_cast<size_t>(extra) > n - 1) return false;
    for (int k = 1; k <= extra; ++k) {
      const unsigned char cc = static_cast<unsigned char>(in[i + static_cast<size_t>(k)]);
      if ((cc >> 6) != 0x2) return false;
      cp = (cp << 6) | (cc & 0x3F);
    }
    i += static_cast<size_t>(extra) + 1;
    // Java's modified UTF-8 (GetStringUTFChars) writes a supplementary character
    // as two 3-byte surrogates: accepted as the UTF-16 code units they are.
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000 && extra != 2)) return false;
    if (cp >= 0xD800 && cp < 0xE000) {
      out->push_back(static_cast<char16_t>(cp));
      continue;
    }
    if (cp >= 0x10000) {
      cp -= 0x10000;
      out->push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
      out->push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
    } else {
      out->push_back(static_cast<char16_t>(cp));
    }
  }
  return true;
}

Result<std::vector<TextSpec>> ParseTexts(const std::string& json) {
  Result<std::vector<TextSpec>> r;
  auto parsed = ParseJson(json);
  if (!parsed.ok()) {
    r.status = parsed.status;
    return r;
  }
  const JsonValue& root = parsed.value;
  if (!root.isArray()) {
    r.status = Status::Fail(kErrInvalidArgument, "texts must be an array");
    return r;
  }
  for (size_t i = 0; i < root.array.size(); ++i) {
    const JsonValue& t = root.array[i];
    if (!t.isObject()) {
      r.status = Bad(i, "", "must be an object");
      return r;
    }
    TextSpec spec;
    const JsonValue* text = t.find("text");
    if (text == nullptr || !text->isString() || text->string.empty()) {
      r.status = Bad(i, "text", "must be a non-empty string");
      return r;
    }
    spec.text = text->string;
    if (!Utf8ToUtf16(spec.text, &spec.text16)) {
      r.status = Bad(i, "text", "is not valid UTF-8");
      return r;
    }
    double a = 0;
    double b = 0;
    if (!Num(t.find("fromUs"), &a) || !Num(t.find("toUs"), &b) || !std::isfinite(a) ||
        !std::isfinite(b)) {
      r.status = Bad(i, "fromUs", "fromUs and toUs must be numbers");
      return r;
    }
    if (a < 0 || b <= a) {
      r.status = Bad(i, "fromUs", "needs 0 <= fromUs < toUs");
      return r;
    }
    spec.fromUs = static_cast<int64_t>(a);
    spec.toUs = static_cast<int64_t>(b);
    if (const JsonValue* s = t.find("style")) {
      auto st = ReadStyle(*s, i, &spec.style);
      if (!st.ok) {
        r.status = st;
        return r;
      }
    }
    if (const JsonValue* p = t.find("position")) {
      if (!ReadXy(p, &spec.posX, &spec.posY)) {
        r.status = Bad(i, "position", "must be { x, y } (fractions of the frame)");
        return r;
      }
    }
    if (const JsonValue* p = t.find("anchor")) {
      if (!ReadXy(p, &spec.anchorX, &spec.anchorY) || spec.anchorX < 0 || spec.anchorX > 1 ||
          spec.anchorY < 0 || spec.anchorY > 1) {
        r.status = Bad(i, "anchor", "must be { x, y } within 0..1");
        return r;
      }
    }
    bool has = false;
    double d = 0;
    if (!OptNum(t, "maxWidth", &d, &has)) {
      r.status = Bad(i, "maxWidth", "must be a number");
      return r;
    }
    if (has) {
      if (!(d > 0 && d <= 1)) {
        r.status = Bad(i, "maxWidth", "must be a fraction of the frame width, 0 < maxWidth <= 1");
        return r;
      }
      spec.maxWidth = d;
    }
    if (!OptNum(t, "scale", &d, &has)) {
      r.status = Bad(i, "scale", "must be a number");
      return r;
    }
    if (has) {
      if (!(d > 0 && d <= 20)) {
        r.status = Bad(i, "scale", "must be > 0 and at most 20");
        return r;
      }
      spec.scale = d;
    }
    if (!OptNum(t, "opacity", &d, &has)) {
      r.status = Bad(i, "opacity", "must be a number");
      return r;
    }
    if (has) {
      if (d < 0 || d > 1) {
        r.status = Bad(i, "opacity", "must be 0..1");
        return r;
      }
      spec.opacity = d;
    }
    if (const JsonValue* w = t.find("words")) {
      if (!w->isNull()) {
        auto st = ReadWords(*w, i, &spec);
        if (!st.ok) {
          r.status = st;
          return r;
        }
      }
    }
    if (const JsonValue* h = t.find("highlight")) {
      if (!h->isNull()) {
        if (!h->isObject()) {
          r.status = Bad(i, "highlight", "must be an object");
          return r;
        }
        HighlightSpec hs;
        if (const JsonValue* c = h->find("color")) {
          Rgba col;
          auto st = ReadColor(c, i, "highlight.color", &col);
          if (!st.ok) {
            r.status = st;
            return r;
          }
          hs.color = col;
        }
        if (const JsonValue* bx = h->find("box")) {
          if (!bx->isNull()) {
            BoxSpec box;
            // A highlight box defaults to a tighter padding than a caption box.
            box.padding = 0.12;
            box.radius = 0.2;
            box.color = Rgba{0.188, 0.82, 0.345, 1};
            auto st = ReadBox(*bx, i, "highlight.box", &box);
            if (!st.ok) {
              r.status = st;
              return r;
            }
            hs.box = box;
          }
        }
        if (!hs.color && !hs.box) {
          r.status = Bad(i, "highlight", "needs a color or a box");
          return r;
        }
        if (spec.words.empty()) {
          r.status = Bad(i, "highlight", "needs words");
          return r;
        }
        spec.highlight = hs;
      }
    }
    r.value.push_back(std::move(spec));
  }
  return r;
}

int ActiveWord(const TextSpec& spec, int64_t tUs) {
  for (size_t i = 0; i < spec.words.size(); ++i) {
    if (tUs >= spec.words[i].fromUs && tUs < spec.words[i].toUs) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
