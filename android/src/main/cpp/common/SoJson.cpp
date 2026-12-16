#include "SoJson.h"

#include "Utf8.h"

#include <charconv>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <cmath>

namespace so {

const JsonValue* JsonValue::find(std::string_view key) const {
  if (type != Type::Object) return nullptr;
  for (const auto& m : members) {
    if (m.first == key) return &m.second;
  }
  return nullptr;
}

bool JsonValue::readInt(int& out) const {
  if (!isNumber()) return false;
  const double truncated = std::trunc(number);
  if (truncated < std::numeric_limits<int>::min() ||
      truncated > std::numeric_limits<int>::max()) return false;
  out = static_cast<int>(truncated);
  return true;
}

bool JsonValue::readInt64(std::string_view input, int64_t& out) const {
  if (!isNumber()) return false;
  const auto token = raw(input);
  int64_t exact;
  const auto parsed = std::from_chars(token.data(), token.data() + token.size(), exact);
  if (parsed.ec == std::errc{} && parsed.ptr == token.data() + token.size()) {
    out = exact;
    return true;
  }
  const double rounded = std::round(number);
  if (rounded < -0x1p63 || rounded >= 0x1p63) return false;
  out = static_cast<int64_t>(rounded);
  return true;
}

namespace {

class Parser {
 public:
  explicit Parser(std::string_view s, size_t pos = 0, int maxDepth = 64)
      : s_(s), pos_(pos), maxDepth_(maxDepth) {}

  JsonParseResult Run(bool whole = true) {
    JsonParseResult result;
    SkipWs();
    if (Value(&result.value, 0)) {
      if (whole) SkipWs();
      if (!whole || pos_ == s_.size()) {
        result.ok = true;
        result.offset = pos_;
        return result;
      }
      error_ = "trailing characters";
    }
    result.error = error_;
    result.offset = pos_;
    return result;
  }

  std::string_view ReadString(std::string& out, size_t& offset) {
    const bool ok = String(&out);
    offset = pos_;
    return ok ? std::string_view{} : std::string_view(error_);
  }

 private:
  void SkipWs() {
    while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\n' || s_[pos_] == '\t' ||
                                s_[pos_] == '\r')) {
      ++pos_;
    }
  }

  bool Lit(const char* lit) {
    size_t n = 0;
    while (lit[n]) ++n;
    if (s_.compare(pos_, n, lit) == 0) {
      pos_ += n;
      return true;
    }
    return false;
  }

  bool Value(JsonValue* v, int depth) {
    v->begin = pos_;
    if (!ReadValue(v, depth)) return false;
    v->end = pos_;
    return true;
  }

  bool ReadValue(JsonValue* v, int depth) {
    if (depth > maxDepth_) {
      error_ = "nesting too deep";
      return false;
    }
    if (pos_ >= s_.size()) {
      error_ = "unexpected end";
      return false;
    }
    const char c = s_[pos_];
    if (c == '{') return Object(v, depth);
    if (c == '[') return Array(v, depth);
    if (c == '"') {
      v->type = JsonValue::Type::String;
      return String(&v->string);
    }
    if (c == 't' && Lit("true")) {
      v->type = JsonValue::Type::Bool;
      v->boolean = true;
      return true;
    }
    if (c == 'f' && Lit("false")) {
      v->type = JsonValue::Type::Bool;
      v->boolean = false;
      return true;
    }
    if (c == 'n' && Lit("null")) {
      v->type = JsonValue::Type::Null;
      return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) return Number(v);
    error_ = "unexpected character";
    return false;
  }

  bool Digits() {
    const size_t start = pos_;
    while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
    return pos_ != start;
  }

  bool BadNumber() {
    error_ = "bad number";
    return false;
  }

  bool Number(JsonValue* v) {
    const size_t start = pos_;
    if (s_[pos_] == '-') ++pos_;
    if (pos_ < s_.size() && s_[pos_] == '0') {
      ++pos_;
    } else if (!Digits()) {
      return BadNumber();
    }
    if (pos_ < s_.size() && s_[pos_] == '.') {
      ++pos_;
      if (!Digits()) return BadNumber();
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      if (!Digits()) return BadNumber();
    }

    const char* first = s_.data() + start;
    const char* last = s_.data() + pos_;
    int64_t integer = 0;
    const auto parsed = std::from_chars(first, last, integer);
    v->type = JsonValue::Type::Number;
    if (parsed.ec == std::errc{} && parsed.ptr == last) {
      v->number = integer == 0 && *first == '-' ? -0.0 : static_cast<double>(integer);
      return true;
    }

    std::istringstream stream{std::string(first, last)};
    stream.imbue(std::locale::classic());
    if (!(stream >> v->number) || !std::isfinite(v->number)) return BadNumber();
    return true;
  }

  bool Hex4(uint32_t* cp) {
    if (pos_ + 4 > s_.size()) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = s_[pos_ + i];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
      else return false;
    }
    pos_ += 4;
    *cp = v;
    return true;
  }

  bool String(std::string* out) {
    ++pos_;  // opening quote
    out->clear();
    while (pos_ < s_.size()) {
      const char c = s_[pos_++];
      if (c == '"') return true;
      if (static_cast<unsigned char>(c) < 0x20) {
        error_ = "unescaped control character";
        return false;
      }
      if (c != '\\') {
        out->push_back(c);
        continue;
      }
      if (pos_ >= s_.size()) break;
      const char e = s_[pos_++];
      switch (e) {
        case '"': out->push_back('"'); break;
        case '\\': out->push_back('\\'); break;
        case '/': out->push_back('/'); break;
        case 'b': out->push_back('\b'); break;
        case 'f': out->push_back('\f'); break;
        case 'n': out->push_back('\n'); break;
        case 'r': out->push_back('\r'); break;
        case 't': out->push_back('\t'); break;
        case 'u': {
          uint32_t cp = 0;
          if (!Hex4(&cp)) {
            error_ = "bad \\u escape";
            return false;
          }
          if (cp >= 0xD800 && cp < 0xDC00 && s_.compare(pos_, 2, "\\u") == 0) {
            const size_t save = pos_;
            pos_ += 2;
            uint32_t lo = 0;
            if (Hex4(&lo) && lo >= 0xDC00 && lo < 0xE000) {
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            } else {
              pos_ = save;
            }
          }
          if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;
          sherpaonnx::Utf8Append(*out, cp);
          break;
        }
        default:
          error_ = "bad escape";
          return false;
      }
    }
    error_ = "unterminated string";
    return false;
  }

  bool Array(JsonValue* v, int depth) {
    ++pos_;
    v->type = JsonValue::Type::Array;
    SkipWs();
    if (pos_ < s_.size() && s_[pos_] == ']') {
      ++pos_;
      return true;
    }
    while (true) {
      SkipWs();
      JsonValue item;
      if (!Value(&item, depth + 1)) return false;
      v->array.push_back(std::move(item));
      SkipWs();
      if (pos_ < s_.size() && s_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (pos_ < s_.size() && s_[pos_] == ']') {
        ++pos_;
        return true;
      }
      error_ = "expected , or ]";
      return false;
    }
  }

  bool Object(JsonValue* v, int depth) {
    ++pos_;
    v->type = JsonValue::Type::Object;
    SkipWs();
    if (pos_ < s_.size() && s_[pos_] == '}') {
      ++pos_;
      return true;
    }
    while (true) {
      SkipWs();
      if (pos_ >= s_.size() || s_[pos_] != '"') {
        error_ = "expected a key";
        return false;
      }
      std::string key;
      if (!String(&key)) return false;
      SkipWs();
      if (pos_ >= s_.size() || s_[pos_] != ':') {
        error_ = "expected :";
        return false;
      }
      ++pos_;
      SkipWs();
      JsonValue item;
      if (!Value(&item, depth + 1)) return false;
      v->members.emplace_back(std::move(key), std::move(item));
      SkipWs();
      if (pos_ < s_.size() && s_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (pos_ < s_.size() && s_[pos_] == '}') {
        ++pos_;
        return true;
      }
      error_ = "expected , or }";
      return false;
    }
  }

  std::string_view s_;
  size_t pos_ = 0;
  int maxDepth_;
  std::string error_;
};

}  // namespace

JsonParseResult ParseJson(std::string_view json, int maxDepth) {
  return Parser(json, 0, maxDepth).Run();
}

std::string JsonParseResult::message() const {
  return "json: " + error + " at byte " + std::to_string(offset);
}

char JsonCursor::Peek() {
  const auto next = json_.find_first_not_of(" \t\r\n", offset_);
  offset_ = next == std::string_view::npos ? json_.size() : next;
  return offset_ == json_.size() ? '\0' : json_[offset_];
}

bool JsonCursor::Consume(char token) {
  if (Peek() != token) return false;
  ++offset_;
  return true;
}

bool JsonCursor::AtEnd() {
  Peek();
  return offset_ == json_.size();
}

void JsonCursor::Expect(char token) {
  if (!Consume(token)) Fail(std::string("expected '") + token + "'");
}

std::string JsonCursor::ParseString() {
  if (Peek() != '"') Fail("expected string");
  Parser parser(json_, offset_);
  std::string value;
  const auto error = parser.ReadString(value, offset_);
  if (!error.empty()) Fail(error);
  return value;
}

int64_t JsonCursor::ParseInt() {
  Peek();
  if (offset_ == json_.size()) Fail("expected integer");
  const char* first = json_.data() + offset_;
  int64_t value = 0;
  const auto parsed = std::from_chars(first, json_.data() + json_.size(), value);
  if (parsed.ec != std::errc{}) Fail("expected integer");
  offset_ += static_cast<size_t>(parsed.ptr - first);
  return value;
}

void JsonCursor::SkipValue() {
  auto parsed = Parser(json_, offset_).Run(false);
  offset_ = parsed.offset;
  if (!parsed.ok) Fail(parsed.error);
}

void JsonCursor::Fail(std::string_view error) const {
  throw std::runtime_error(std::string(name_) + ": " + std::string(error) +
                           " at byte " + std::to_string(offset_));
}

}  // namespace so
