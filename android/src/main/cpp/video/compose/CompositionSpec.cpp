#include "compose/CompositionSpec.h"

#include <cmath>

#include "compose/ColorString.h"
#include "compose/text/MiniJson.h"
#include "compose/text/TextSpec.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

using text::JsonValue;

Status Bad(const std::string& what) {
  return Status::Fail(kErrInvalidArgument, "composition: " + what);
}

bool Num(const JsonValue& obj, const char* key, double* out) {
  const JsonValue* v = obj.find(key);
  if (v == nullptr || v->isNull()) return false;
  if (!v->isNumber()) return false;
  *out = v->number;
  return true;
}

Status ReadNumber(const JsonValue& obj, const char* key, const std::string& at, double* out) {
  const JsonValue* v = obj.find(key);
  if (v == nullptr || v->isNull()) return Status::Ok();
  if (!v->isNumber() || !std::isfinite(v->number)) return Bad(at + "." + key + " must be a number");
  *out = v->number;
  return Status::Ok();
}

Status ReadLayer(const JsonValue& l, size_t i, LayerSpec* out) {
  const std::string at = "layers[" + std::to_string(i) + "]";
  if (!l.isObject()) return Bad(at + " must be an object");
  LayerInput& li = out->layer;
  double source = 0;
  if (!Num(l, "source", &source)) return Bad(at + ".source is required");
  li.sourceIndex = static_cast<int>(source);
  double v = 0;
  if (!Num(l, "fromUs", &v)) return Bad(at + ".fromUs is required");
  li.fromUs = static_cast<int64_t>(v);
  if (!Num(l, "toUs", &v)) return Bad(at + ".toUs is required");
  li.toUs = static_cast<int64_t>(v);
  double sourceIn = 0;
  Status st = ReadNumber(l, "sourceInUs", at, &sourceIn);
  if (!st.ok) return st;
  li.sourceInUs = static_cast<int64_t>(sourceIn);
  for (auto f : {std::make_pair("cx", &li.cx), std::make_pair("cy", &li.cy),
                 std::make_pair("w", &li.w), std::make_pair("rotation", &li.rotationDeg),
                 std::make_pair("cornerRadius", &li.cornerRadius),
                 std::make_pair("opacity", &li.opacity), std::make_pair("volume", &out->volume)}) {
    st = ReadNumber(l, f.first, at, f.second);
    if (!st.ok) return st;
  }
  double z = 0;
  st = ReadNumber(l, "z", at, &z);
  if (!st.ok) return st;
  if (z != std::floor(z) || std::fabs(z) > 2147483647.0) {
    return Bad(at + ".z must be an integer");
  }
  li.z = static_cast<int>(z);
  if (const JsonValue* c = l.find("sourceRect"); c != nullptr && !c->isNull()) {
    if (!c->isArray() || c->array.size() != 4) return Bad(at + ".sourceRect must be [x, y, w, h]");
    double r[4];
    for (int k = 0; k < 4; ++k) {
      if (!c->array[k].isNumber()) return Bad(at + ".sourceRect must be [x, y, w, h]");
      r[k] = c->array[k].number;
    }
    li.crop = RectD{r[0], r[1], r[2], r[3]};
  }
  if (const JsonValue* s = l.find("shape"); s != nullptr && !s->isNull()) {
    if (!s->isString()) return Bad(at + ".shape must be 'rect', 'round' or 'circle'");
    if (s->string == "rect") {
      li.shape = LayerShape::Rect;
    } else if (s->string == "round") {
      li.shape = LayerShape::Round;
    } else if (s->string == "circle") {
      li.shape = LayerShape::Circle;
    } else {
      return Bad(at + ".shape must be 'rect', 'round' or 'circle'");
    }
  }
  if (const JsonValue* b = l.find("border"); b != nullptr && !b->isNull()) {
    if (!b->isObject()) return Bad(at + ".border must be { width, color }");
    st = ReadNumber(*b, "width", at + ".border", &li.borderWidth);
    if (!st.ok) return st;
    if (const JsonValue* col = b->find("color"); col != nullptr && !col->isNull()) {
      Rgba rgba;
      if (!col->isString() || !ParseColorString(col->string, &rgba)) {
        return Bad(at + ".border.color must be " + kColorStringGrammar);
      }
      li.borderColor = rgba;
    }
  }
  return Status::Ok();
}

Status ReadColour(const JsonValue& c, ColourSpec* out) {
  if (!c.isObject()) return Bad("color must be an object");
  if (const JsonValue* d = c.find("dynamicRange"); d != nullptr && !d->isNull()) {
    if (d->isString() && d->string == "sdr") {
      out->request.range = DynamicRange::Sdr;
    } else if (d->isString() && d->string == "keepHdr") {
      out->request.range = DynamicRange::KeepHdr;
    } else {
      return Bad("color.dynamicRange must be 'sdr' or 'keepHdr'");
    }
  }
  if (const JsonValue* f = c.find("hdrFormat"); f != nullptr && !f->isNull()) {
    if (f->isString() && f->string == "hlg") {
      out->request.format = HdrFormat::Hlg;
    } else if (f->isString() && f->string == "pq") {
      out->request.format = HdrFormat::Pq;
    } else {
      return Bad("color.hdrFormat must be 'hlg' or 'pq'");
    }
  }
  if (const JsonValue* d = c.find("dolbyVision"); d != nullptr && !d->isNull()) {
    if (d->isString() && d->string == "drop") {
      out->dolbyVision = DolbyVisionMode::Drop;
    } else if (d->isString() && d->string == "regenerate") {
      out->dolbyVision = DolbyVisionMode::Regenerate;
    } else {
      return Bad("color.dolbyVision must be 'drop' or 'regenerate'");
    }
  }
  if (const JsonValue* l = c.find("luts"); l != nullptr && !l->isNull()) {
    if (!l->isArray()) return Bad("color.luts must be an array of paths");
    for (const JsonValue& p : l->array) {
      if (!p.isString() || p.string.empty()) return Bad("color.luts must be an array of paths");
      out->luts.push_back(p.string);
    }
  }
  if (const JsonValue* p = c.find("pieces"); p != nullptr && !p->isNull()) {
    if (!p->isArray()) return Bad("color.pieces must be an array");
    for (size_t i = 0; i < p->array.size(); ++i) {
      LookSpec look;
      if (!p->array[i].isNull()) {
        Status st = ParseLookJson(p->array[i], "segments[" + std::to_string(i) + "].color",
                                  out->luts.size(), &look);
        if (!st.ok) return st;
      }
      out->pieces.push_back(look);
    }
  }
  return Status::Ok();
}

}  // namespace

Status ParseLookJson(const JsonValue& v, const std::string& at, size_t lutCount, LookSpec* out) {
  *out = LookSpec{};
  if (!v.isObject()) return Bad(at + " must be an object");
  if (const JsonValue* o = v.find("override"); o != nullptr && !o->isNull()) {
    if (!o->isObject()) return Bad(at + ".override must be an object");
    if (const JsonValue* c = o->find("curve"); c != nullptr && !c->isNull()) {
      const std::string s = c->isString() ? c->string : "";
      if (s == "sdr") {
        out->override.transfer = h273::kTransferBt709;
      } else if (s == "hlg") {
        out->override.transfer = h273::kTransferHlg;
      } else if (s == "pq") {
        out->override.transfer = h273::kTransferPq;
      } else if (s == "appleLog") {
        out->override.transfer = h273::kTransferBt709;
        out->override.log = LogCurve::AppleLog;
      } else if (s == "log") {
        out->override.transfer = h273::kTransferBt709;
        out->override.log = LogCurve::Other;
      } else {
        return Bad(at + ".override.curve must be 'sdr', 'hlg', 'pq', 'appleLog' or 'log'");
      }
    }
    double prim = 0;
    Status st = ReadNumber(*o, "primaries", at + ".override", &prim);
    if (!st.ok) return st;
    if (prim != 0) {
      Chromaticities ch;
      if (prim != std::floor(prim) || !PrimariesChromaticities(static_cast<int>(prim), &ch)) {
        return Bad(at + ".override.primaries must be an H.273 primaries code (1, 5, 6, 9, 11, 12)");
      }
      out->override.primaries = static_cast<int>(prim);
    }
  }
  if (const JsonValue* l = v.find("lut"); l != nullptr && !l->isNull()) {
    if (!l->isObject()) return Bad(at + ".lut must be an object");
    double index = -1;
    if (!Num(*l, "index", &index) || index < 0 || index != std::floor(index) ||
        index >= static_cast<double>(lutCount)) {
      return Bad(at + ".lut.index must name a LUT of color.luts");
    }
    out->lut = static_cast<int>(index);
    Status st = ReadNumber(*l, "strength", at + ".lut", &out->strength);
    if (!st.ok) return st;
    if (out->strength < 0 || out->strength > 1) return Bad(at + ".lut.strength must be 0..1");
    if (const JsonValue* s = l->find("inputSpace"); s != nullptr && !s->isNull()) {
      const std::string n = s->isString() ? s->string : "";
      if (n == "rec709") {
        out->inputSpace = LutInputSpace::Rec709;
      } else if (n == "appleLog") {
        out->inputSpace = LutInputSpace::AppleLog;
      } else if (n == "linear") {
        out->inputSpace = LutInputSpace::Linear;
      } else if (n == "source") {
        out->inputSpace = LutInputSpace::Source;
      } else {
        return Bad(at + ".lut.inputSpace must be 'rec709', 'appleLog', 'linear' or 'source'");
      }
    }
  }
  return Status::Ok();
}

Status ParseCompositionJson(const std::string& json, CompositionSpec* out) {
  *out = CompositionSpec();
  if (json.empty()) return Status::Ok();
  auto parsed = text::ParseJson(json);
  if (!parsed.ok()) return parsed.status;
  const JsonValue& root = parsed.value;
  if (!root.isObject()) return Bad("must be an object");
  // Colour first: looks of layers name its LUTs.
  if (const JsonValue* c = root.find("color"); c != nullptr && !c->isNull()) {
    Status st = ReadColour(*c, &out->colour);
    if (!st.ok) return st;
  }
  if (const JsonValue* s = root.find("sources"); s != nullptr && !s->isNull()) {
    if (!s->isArray()) return Bad("sources must be an array");
    for (size_t i = 0; i < s->array.size(); ++i) {
      const JsonValue& e = s->array[i];
      const std::string at = "sources[" + std::to_string(i) + "]";
      CompositionSourceSpec src;
      const JsonValue* video = e.isObject() ? e.find("video") : nullptr;
      const JsonValue* image = e.isObject() ? e.find("image") : nullptr;
      if (video != nullptr && video->isString() && !video->string.empty() && image == nullptr) {
        src.bufferId = video->string;
      } else if (image != nullptr && image->isString() && !image->string.empty() &&
                 video == nullptr) {
        src.image = true;
        src.imagePath = image->string;
      } else {
        return Bad(at + " must be { video: bufferId } or { image: path }");
      }
      out->sources.push_back(std::move(src));
    }
  }
  if (const JsonValue* p = root.find("pieces"); p != nullptr && !p->isNull()) {
    if (!p->isArray()) return Bad("pieces must be an array");
    for (const JsonValue& e : p->array) {
      if (!e.isNumber() || e.number < 0 || e.number != std::floor(e.number)) {
        return Bad("pieces must be source indices");
      }
      out->pieces.push_back(static_cast<int>(e.number));
    }
  }
  if (const JsonValue* l = root.find("layers"); l != nullptr && !l->isNull()) {
    if (!l->isArray()) return Bad("layers must be an array");
    for (size_t i = 0; i < l->array.size(); ++i) {
      LayerSpec spec;
      Status st = ReadLayer(l->array[i], i, &spec);
      if (!st.ok) return st;
      if (!std::isfinite(spec.volume) || spec.volume < 0 || spec.volume > 4) {
        return Bad("layers[" + std::to_string(i) + "].volume must be 0..4");
      }
      if (const JsonValue* c = l->array[i].find("color"); c != nullptr && !c->isNull()) {
        st = ParseLookJson(*c, "layers[" + std::to_string(i) + "].color",
                           out->colour.luts.size(), &spec.look);
        if (!st.ok) return st;
      }
      out->layers.push_back(spec);
    }
  }
  return Status::Ok();
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
