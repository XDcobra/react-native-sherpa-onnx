#pragma once

/**
 * Minimal JSON encode/decode for TxtSpatialSpan arrays (Android JNI bridge).
 * Schema matches iOS txtSpatialSpanToDict / Kotlin TextSpatialSpan.
 */

#include "../common/SoJson.h"
#include "../common/SoJsonEscape.h"
#include "TxtLiveEntry.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace txt_span_json {
namespace detail {

inline bool ParseSpan(const so::JsonValue& object, std::string_view json, TxtSpatialSpan& span) {
  if (!object.isObject()) return false;
  for (const auto& [key, field] : object.members) {
    if (key == "utf16Start") {
      if (!field.readInt(span.utf16Start)) return false;
    } else if (key == "utf16End") {
      if (!field.readInt(span.utf16End)) return false;
    } else if (key == "level") {
      if (!field.isString()) return false;
      span.level = field.string;
    } else if (key == "sourceImageBufferId") {
      if (!field.isString()) return false;
      span.sourceImageBufferId = field.string;
    } else if (key == "frameIndex") {
      if (!field.readInt(span.frameIndex)) return false;
    } else if (key == "quad") {
      if (!field.isArray() || field.array.size() != 8) return false;
      for (size_t i = 0; i < field.array.size(); ++i) {
        if (!field.array[i].isNumber()) return false;
        span.quad[i] = static_cast<float>(field.array[i].number);
      }
    } else if (key == "origin") {
      if (!field.isString()) return false;
      span.origin = field.string;
    } else if (key == "confidence") {
      if (!field.isNumber()) return false;
      span.hasConfidence = true;
      span.confidence = static_cast<float>(field.number);
    } else if (key == "pageNumber") {
      if (!field.readInt(span.pageNumber)) return false;
      span.hasPageNumber = true;
    } else if (key == "ptsUs") {
      if (!field.readInt64(json, span.ptsUs)) return false;
      span.hasPtsUs = true;
    } else if (key == "pageWidth") {
      if (!field.isNumber()) return false;
      span.hasPageWidth = true;
      span.pageWidth = static_cast<float>(field.number);
    } else if (key == "pageHeight") {
      if (!field.isNumber()) return false;
      span.hasPageHeight = true;
      span.pageHeight = static_cast<float>(field.number);
    } else if (key == "sectionIndex") {
      if (!field.readInt(span.sectionIndex)) return false;
      span.hasSectionIndex = true;
    } else if (key == "href") {
      if (!field.isString()) return false;
      span.href = field.string;
    }
  }
  return true;
}

}  // namespace detail

inline std::string encode(const std::vector<TxtSpatialSpan> &spans) {
  std::ostringstream out;
  out << '[';
  for (size_t i = 0; i < spans.size(); ++i) {
    if (i > 0) out << ',';
    const TxtSpatialSpan &s = spans[i];
    out << '{';
    out << "\"utf16Start\":" << s.utf16Start;
    out << ",\"utf16End\":" << s.utf16End;
    out << ",\"level\":";
    so::AppendSoJsonString(out, s.level.empty() ? "line" : s.level);
    out << ",\"sourceImageBufferId\":";
    so::AppendSoJsonString(out, s.sourceImageBufferId);
    out << ",\"frameIndex\":" << s.frameIndex;
    out << ",\"quad\":[";
    for (int q = 0; q < 8; ++q) {
      if (q > 0) out << ',';
      out << s.quad[q];
    }
    out << "],\"origin\":";
    so::AppendSoJsonString(out, s.origin.empty() ? "ocr" : s.origin);
    if (s.hasConfidence) out << ",\"confidence\":" << s.confidence;
    if (s.hasPageNumber) out << ",\"pageNumber\":" << s.pageNumber;
    if (s.hasPtsUs) out << ",\"ptsUs\":" << s.ptsUs;
    if (s.hasPageWidth) out << ",\"pageWidth\":" << s.pageWidth;
    if (s.hasPageHeight) out << ",\"pageHeight\":" << s.pageHeight;
    if (s.hasSectionIndex) out << ",\"sectionIndex\":" << s.sectionIndex;
    if (!s.href.empty()) {
      out << ",\"href\":";
      so::AppendSoJsonString(out, s.href);
    }
    out << '}';
  }
  out << ']';
  return out.str();
}

inline bool decode(const std::string &json, std::vector<TxtSpatialSpan> *out) {
  if (!out) return false;
  out->clear();
  if (json.empty()) return true;
  const auto parsed = so::ParseJson(json);
  if (!parsed.ok || !parsed.value.isArray()) return false;
  std::vector<TxtSpatialSpan> spans;
  spans.reserve(parsed.value.array.size());
  for (const auto& item : parsed.value.array) {
    TxtSpatialSpan span;
    if (!detail::ParseSpan(item, json, span)) return false;
    spans.push_back(std::move(span));
  }
  *out = std::move(spans);
  return true;
}

inline std::string encodeSlice(const std::vector<TxtSpatialSpan> &spans, int start, int maxCount) {
  if (start < 0 || maxCount <= 0 || start >= (int)spans.size()) {
    return "[]";
  }
  int end = std::min(start + maxCount, (int)spans.size());
  std::vector<TxtSpatialSpan> slice(spans.begin() + start, spans.begin() + end);
  return encode(slice);
}

inline std::string encodeTokensSlice(const std::vector<std::string> &tokens, int start, int maxCount) {
  std::ostringstream out;
  out << '[';
  if (start < 0 || maxCount <= 0 || start >= (int)tokens.size()) {
    out << ']';
    return out.str();
  }
  int end = std::min(start + maxCount, (int)tokens.size());
  for (int i = start; i < end; ++i) {
    if (i > start) out << ',';
    so::AppendSoJsonString(out, tokens[(size_t)i]);
  }
  out << ']';
  return out.str();
}

/** JSON array of a slice of whole µs values (token times). */
inline std::string encodeInt64Slice(const std::vector<int64_t> &values, int start, int maxCount) {
  std::ostringstream out;
  out << '[';
  if (start < 0 || maxCount <= 0 || start >= (int)values.size()) {
    out << ']';
    return out.str();
  }
  int end = std::min(start + maxCount, (int)values.size());
  for (int i = start; i < end; ++i) {
    if (i > start) out << ',';
    out << values[(size_t)i];
  }
  out << ']';
  return out.str();
}

}  // namespace txt_span_json
