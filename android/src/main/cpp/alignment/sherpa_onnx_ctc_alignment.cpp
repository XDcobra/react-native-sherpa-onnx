/**
 * sherpa_onnx_ctc_alignment.cpp — shared CTC alignment core (ORT C API).
 */
#if defined(__linux__) && !defined(__ANDROID__)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include "sherpa_onnx_ctc_alignment.hpp"
#include "../common/SoError.h"
#include "ort/ApplyOrtProvider.h"
#include "ort/ProviderError.h"
#include "ort/ProviderLadder.h"
#include "ort/NativeRunGuard.h"
#include "ort/OomInjection.h"

#include <algorithm>
#include <cstdarg>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <locale.h>
#include <mutex>
#include <new>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__ANDROID__) || defined(__APPLE__)
#include <xlocale.h>
#elif defined(__linux__)
#include <locale.h>
#endif

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#if defined(__has_include)
#if __has_include(<onnxruntime/core/session/onnxruntime_c_api.h>)
#include <onnxruntime/core/session/onnxruntime_c_api.h>
#define SHERPA_ONNX_HAS_ORT_C_API 1
#endif
#endif

namespace sherpa_onnx {
namespace ctc_alignment {
namespace {

#if defined(SHERPA_ONNX_HAS_ORT_C_API)

// The ONNX Runtime C API turns a std::bad_alloc inside Run / CreateSession into a
// status that carries what() ("std::bad_alloc") or the arena text ("Failed to
// allocate memory ..."). It is rethrown as a std::bad_alloc so the module's typed
// out-of-memory handling applies; the status text is kept.
static void CheckOrtStatus(const OrtApi* api, OrtStatus* status, const char* prefix) {
  if (status == nullptr) {
    return;
  }
  std::string message(prefix);
  message += ": ";
  message += api->GetErrorMessage(status);
  api->ReleaseStatus(status);
  if (sherpaonnx::IsAllocationFailureText(message.c_str())) {
    throw sherpaonnx::NativeBadAlloc(std::move(message));
  }
  throw std::runtime_error(message);
}

static const OrtApi* ResolveOrtApiForAlignment() {
  const OrtApiBase* base = OrtGetApiBase();
  if (base == nullptr) {
    throw std::runtime_error(
        "ONNX Runtime is not available (OrtGetApiBase returned null). "
        "Subtitle-accurate alignment requires ONNX Runtime.");
  }
  const char* rtVersion = "unknown";
  if (base->GetVersionString != nullptr) {
    rtVersion = base->GetVersionString();
  }
  constexpr uint32_t kMinOrtApiVersion = 17;
  for (uint32_t ver = ORT_API_VERSION; ver >= kMinOrtApiVersion; --ver) {
    const OrtApi* api = base->GetApi(ver);
    if (api != nullptr && api->CreateEnv != nullptr && api->CreateSession != nullptr) {
      return api;
    }
  }
  std::ostringstream oss;
  oss << "ONNX Runtime API mismatch: GetApi() returned null for API " << ORT_API_VERSION << " down to "
      << kMinOrtApiVersion << ". Runtime version string: " << rtVersion;
  throw std::runtime_error(oss.str());
}

#endif  // SHERPA_ONNX_HAS_ORT_C_API

static locale_t AcquireEnUsUtf8Locale() {
  static locale_t loc = nullptr;
  if (loc == nullptr) {
    loc = newlocale(LC_CTYPE_MASK, "en_US.UTF-8", static_cast<locale_t>(0));
    if (loc == nullptr) {
      loc = newlocale(LC_CTYPE_MASK, "C.UTF-8", static_cast<locale_t>(0));
    }
    if (loc == nullptr) {
      loc = newlocale(LC_CTYPE_MASK, "C", static_cast<locale_t>(0));
    }
  }
  return loc;
}

static char32_t UpperCodePointEnUs(char32_t cp) {
  locale_t L = AcquireEnUsUtf8Locale();
  if (cp <= 0xFFFFu) {
    wint_t w = towupper_l(static_cast<wint_t>(cp), L);
    if (w != static_cast<wint_t>(WEOF)) {
      return static_cast<char32_t>(w);
    }
  }
  return cp;
}

static char32_t LowerCodePointEnUs(char32_t cp) {
  locale_t L = AcquireEnUsUtf8Locale();
  if (cp <= 0xFFFFu) {
    wint_t w = towlower_l(static_cast<wint_t>(cp), L);
    if (w != static_cast<wint_t>(WEOF)) {
      return static_cast<char32_t>(w);
    }
  }
  return cp;
}

static void LogAlignmentDebug(const char* fmt, ...) {
#if defined(__ANDROID__)
  va_list args;
  va_start(args, fmt);
  __android_log_vprint(ANDROID_LOG_INFO, "SherpaOnnxAlignment", fmt, args);
  va_end(args);
#else
  (void)fmt;
#endif
}

static bool IsUnicodeWhitespace(char32_t c) {
  if (c <= 0xFFu) {
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0x0Bu || c == 0x0Cu) {
      return true;
    }
    if (c == 0x85u) {
      return true;
    }
    return false;
  }
  if (c == 0x00A0 || c == 0x1680 || c == 0x202F || c == 0x205F || c == 0x3000) {
    return true;
  }
  if (c >= 0x2000 && c <= 0x200A) {
    return true;
  }
  if (c == 0x2028 || c == 0x2029) {
    return true;
  }
  return false;
}

static bool Utf8DecodeOne(const std::string& s, size_t& i, char32_t& out) {
  const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data());
  const size_t n = s.size();
  if (i >= n) {
    return false;
  }
  const unsigned char c0 = p[i];
  if (c0 < 0x80u) {
    out = c0;
    i += 1;
    return true;
  }
  if ((c0 & 0xE0u) == 0xC0u && i + 1 < n) {
    const unsigned char c1 = p[i + 1];
    if ((c1 & 0xC0u) != 0x80u) {
      return false;
    }
    out = (static_cast<char32_t>(c0 & 0x1Fu) << 6) | static_cast<char32_t>(c1 & 0x3Fu);
    i += 2;
    return true;
  }
  if ((c0 & 0xF0u) == 0xE0u && i + 2 < n) {
    const unsigned char c1 = p[i + 1];
    const unsigned char c2 = p[i + 2];
    if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) {
      return false;
    }
    out = (static_cast<char32_t>(c0 & 0x0Fu) << 12) | (static_cast<char32_t>(c1 & 0x3Fu) << 6) |
          static_cast<char32_t>(c2 & 0x3Fu);
    i += 3;
    return true;
  }
  if ((c0 & 0xF8u) == 0xF0u && i + 3 < n) {
    const unsigned char c1 = p[i + 1];
    const unsigned char c2 = p[i + 2];
    const unsigned char c3 = p[i + 3];
    if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) {
      return false;
    }
    out = (static_cast<char32_t>(c0 & 0x07u) << 18) | (static_cast<char32_t>(c1 & 0x3Fu) << 12) |
          (static_cast<char32_t>(c2 & 0x3Fu) << 6) | static_cast<char32_t>(c3 & 0x3Fu);
    i += 4;
    return true;
  }
  return false;
}

static void Utf8Append(std::string& s, char32_t cp) {
  if (cp < 0x80u) {
    s.push_back(static_cast<char>(cp));
    return;
  }
  if (cp < 0x800u) {
    s.push_back(static_cast<char>(0xC0u | ((cp >> 6) & 0x1Fu)));
    s.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    return;
  }
  if (cp < 0x10000u) {
    s.push_back(static_cast<char>(0xE0u | ((cp >> 12) & 0x0Fu)));
    s.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    s.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    return;
  }
  s.push_back(static_cast<char>(0xF0u | ((cp >> 18) & 0x07u)));
  s.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
  s.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
  s.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
}

static std::string Utf8MapCase(
    const std::string& utf8,
    char32_t (*mapper)(char32_t)) {
  std::string out;
  out.reserve(utf8.size());
  size_t i = 0;
  while (i < utf8.size()) {
    char32_t cp = 0;
    if (!Utf8DecodeOne(utf8, i, cp)) {
      throw std::runtime_error("Invalid UTF-8 in alignment text");
    }
    Utf8Append(out, mapper(cp));
  }
  return out;
}

static std::string Utf8UpperEnUs(const std::string& utf8) {
  return Utf8MapCase(utf8, UpperCodePointEnUs);
}

static std::string Utf8LowerEnUs(const std::string& utf8) {
  return Utf8MapCase(utf8, LowerCodePointEnUs);
}

// Four hex digits at json[i..i+4) as a UTF-16 code unit; false when they are not four hex digits.
static bool ParseJsonHex4(const std::string& json, size_t i, uint32_t& out) {
  if (i + 4 > json.size()) {
    return false;
  }
  uint32_t v = 0;
  for (size_t k = 0; k < 4; ++k) {
    const char h = json[i + k];
    v <<= 4;
    if (h >= '0' && h <= '9') {
      v += static_cast<uint32_t>(h - '0');
    } else if (h >= 'a' && h <= 'f') {
      v += static_cast<uint32_t>(h - 'a' + 10);
    } else if (h >= 'A' && h <= 'F') {
      v += static_cast<uint32_t>(h - 'A' + 10);
    } else {
      return false;
    }
  }
  out = v;
  return true;
}

// The escape that starts at json[i] (the character after the backslash), decoded to UTF-8 into
// `key`; `i` moves past it. Python's json.dump writes every non-ASCII token as \uXXXX (with a
// surrogate pair above U+FFFF), so these must come out as the character, as JSON.parse does.
static void ParseJsonEscape(const std::string& json, size_t& i, std::string& key) {
  const char e = json[i++];
  switch (e) {
    case '"':
    case '\\':
    case '/': key.push_back(e); return;
    case 'b': key.push_back('\b'); return;
    case 'f': key.push_back('\f'); return;
    case 'n': key.push_back('\n'); return;
    case 'r': key.push_back('\r'); return;
    case 't': key.push_back('\t'); return;
    case 'u': {
      uint32_t cp = 0;
      if (!ParseJsonHex4(json, i, cp)) {
        throw std::runtime_error("Vocabulary JSON: bad \\u escape");
      }
      i += 4;
      if (cp >= 0xD800 && cp <= 0xDBFF) {
        uint32_t lo = 0;
        if (i + 6 <= json.size() && json[i] == '\\' && json[i + 1] == 'u' &&
            ParseJsonHex4(json, i + 2, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
          cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          i += 6;
        } else {
          cp = 0xFFFD;  // a lone high surrogate has no UTF-8 form
        }
      } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
        cp = 0xFFFD;
      }
      Utf8Append(key, static_cast<char32_t>(cp));
      return;
    }
    default: throw std::runtime_error("Vocabulary JSON: unknown escape");
  }
}

static std::unordered_map<std::string, int32_t> ParseVocabJson(const std::string& json) {
  std::unordered_map<std::string, int32_t> vocab;
  size_t i = 0;
  // A UTF-8 byte order mark in front of the text (some editors add one) is not part of the JSON.
  if (json.size() >= 3 && static_cast<unsigned char>(json[0]) == 0xEF &&
      static_cast<unsigned char>(json[1]) == 0xBB && static_cast<unsigned char>(json[2]) == 0xBF) {
    i = 3;
  }
  auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
  auto skip_ws = [&]() {
    while (i < json.size() && is_space(json[i])) {
      ++i;
    }
  };
  skip_ws();
  if (i >= json.size() || json[i] != '{') {
    throw std::runtime_error("Vocabulary JSON must be an object");
  }
  ++i;
  while (true) {
    skip_ws();
    if (i < json.size() && json[i] == '}') {
      ++i;
      break;
    }
    if (i >= json.size() || json[i] != '"') {
      throw std::runtime_error("Vocabulary JSON: expected string key");
    }
    ++i;
    std::string key;
    while (i < json.size()) {
      char c = json[i];
      if (c == '"') {
        ++i;
        break;
      }
      if (c == '\\' && i + 1 < json.size()) {
        ++i;
        ParseJsonEscape(json, i, key);
        continue;
      }
      key.push_back(c);
      ++i;
    }
    skip_ws();
    if (i >= json.size() || json[i] != ':') {
      throw std::runtime_error("Vocabulary JSON: expected ':'");
    }
    ++i;
    skip_ws();
    bool neg = false;
    if (i < json.size() && json[i] == '-') {
      neg = true;
      ++i;
    }
    if (i >= json.size() || json[i] < '0' || json[i] > '9') {
      throw std::runtime_error("Vocabulary JSON: expected integer value");
    }
    int64_t val = 0;
    while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
      val = val * 10 + (json[i] - '0');
      ++i;
    }
    if (neg) {
      val = -val;
    }
    if (val < INT32_MIN || val > INT32_MAX) {
      throw std::runtime_error("Vocabulary JSON: id out of range");
    }
    if (!key.empty()) {
      vocab[key] = static_cast<int32_t>(val);
    }
    skip_ws();
    if (i < json.size() && json[i] == ',') {
      ++i;
      continue;
    }
    skip_ws();
    if (i < json.size() && json[i] == '}') {
      ++i;
      break;
    }
    throw std::runtime_error("Vocabulary JSON: expected ',' or '}'");
  }
  if (vocab.empty()) {
    throw std::runtime_error("Vocabulary JSON has no valid entries");
  }
  return vocab;
}

static std::unordered_map<std::string, int32_t> DefaultWav2Vec2Vocab() {
  return {
      {"<pad>", 0}, {"<s>", 1}, {"</s>", 2}, {"<unk>", 3}, {"|", 4},
      {"E", 5},     {"T", 6},   {"A", 7},    {"O", 8},    {"N", 9},
      {"I", 10},    {"H", 11},  {"S", 12},   {"R", 13},   {"D", 14},
      {"L", 15},    {"U", 16},  {"W", 17},   {"M", 18},   {"C", 19},
      {"F", 20},    {"G", 21},  {"Y", 22},   {"P", 23},   {"B", 24},
      {"V", 25},    {"K", 26},  {"'", 27},   {"X", 28},   {"J", 29},
      {"Q", 30},    {"Z", 31},
  };
}

static bool TryReadTextFile(const std::filesystem::path& path, std::string* out) {
  if (out == nullptr) {
    return false;
  }
  std::ifstream ifs(path, std::ios::in | std::ios::binary);
  if (!ifs.is_open()) {
    return false;
  }
  std::ostringstream oss;
  oss << ifs.rdbuf();
  *out = oss.str();
  return true;
}

static int32_t LookupFirstKey(
    const std::unordered_map<std::string, int32_t>& vocab,
    std::initializer_list<const char*> keys,
    int32_t fallback) {
  for (const char* key : keys) {
    auto it = vocab.find(key);
    if (it != vocab.end()) {
      return it->second;
    }
  }
  return fallback;
}

/**
 * Prefer the blank-like key with the smallest id. MMS ships both
 * `<blank>`=0 (true CTC blank) and `<pad>`=1; EN only has `<pad>`=0.
 */
static int32_t ResolveBlankId(const std::unordered_map<std::string, int32_t>& vocab) {
  static const char* kBlankKeys[] = {"<pad>", "<blank>", "[PAD]", "<blk>", "blank"};
  bool found = false;
  int32_t best = 0;
  for (const char* key : kBlankKeys) {
    auto it = vocab.find(key);
    if (it == vocab.end()) {
      continue;
    }
    if (!found || it->second < best) {
      best = it->second;
      found = true;
    }
  }
  return found ? best : 0;
}

static CaseMode DetectCaseMode(const std::unordered_map<std::string, int32_t>& vocab) {
  bool has_upper = false;
  bool has_lower = false;
  for (char c = 'A'; c <= 'Z'; ++c) {
    if (vocab.find(std::string(1, c)) != vocab.end()) {
      has_upper = true;
    }
    if (vocab.find(std::string(1, static_cast<char>(c - 'A' + 'a'))) != vocab.end()) {
      has_lower = true;
    }
  }
  if (has_upper && !has_lower) {
    return CaseMode::kUpper;
  }
  if (has_lower && !has_upper) {
    return CaseMode::kLower;
  }
  return CaseMode::kNone;
}

static bool VocabLooksUsable(const std::unordered_map<std::string, int32_t>& vocab) {
  return !vocab.empty();
}

static AlignmentVocabProfile BuildProfileFromVocab(
    std::unordered_map<std::string, int32_t> vocab) {
  AlignmentVocabProfile profile;
  profile.vocab = std::move(vocab);
  profile.blankId = ResolveBlankId(profile.vocab);
  profile.unkId = LookupFirstKey(
      profile.vocab, {"<unk>", "[UNK]"}, profile.blankId);
  auto delimIt = profile.vocab.find("|");
  profile.wordDelimiterId =
      delimIt != profile.vocab.end() ? delimIt->second : -1;
  profile.caseMode = DetectCaseMode(profile.vocab);
  profile.frameSeconds = 0.02;
  return profile;
}

static std::string TryLoadSidecarVocabJson(const std::string& model_path) {
  try {
    namespace fs = std::filesystem;
    fs::path model_p(model_path);
    fs::path model_dir = model_p.parent_path();
    if (model_dir.empty() && fs::is_directory(model_p)) {
      model_dir = model_p;
    }
    const fs::path vocab_path = model_dir / "vocab.json";
    if (!model_dir.empty() && fs::exists(vocab_path) && fs::is_regular_file(vocab_path)) {
      std::string content;
      if (TryReadTextFile(vocab_path, &content) && !content.empty()) {
        return content;
      }
    }
  } catch (...) {
    // Ignore optional sidecar load failures.
  }
  return {};
}

}  // namespace

AlignmentVocabProfile ResolveVocabProfile(
    const std::string& model_path,
    const std::string& vocab_json_utf8) {
  AlignmentVocabProfile profile;
  const char* source = "default";
  if (!vocab_json_utf8.empty()) {
    // A vocabulary the caller named is the one to use: one that does not parse (or is empty) is
    // an init failure, not a silent switch to the English defaults (wrong timings, no notice).
    try {
      auto parsed = ParseVocabJson(vocab_json_utf8);
      if (!VocabLooksUsable(parsed)) {
        throw std::runtime_error("Vocabulary JSON has no entries");
      }
      profile = BuildProfileFromVocab(std::move(parsed));
    } catch (const std::bad_alloc&) {
      throw;
    } catch (const std::exception& e) {
      throw SoCodedError("ALIGNMENT_INIT_FAILED", std::string("the explicit vocabulary is not usable: ") +
                               e.what());
    }
    source = "explicit";
  } else {
    // A sidecar vocab.json is optional: one that does not parse falls back to the defaults.
    try {
      const std::string sidecar = TryLoadSidecarVocabJson(model_path);
      if (!sidecar.empty()) {
        auto parsed = ParseVocabJson(sidecar);
        if (VocabLooksUsable(parsed)) {
          profile = BuildProfileFromVocab(std::move(parsed));
          source = "sidecar";
        } else {
          profile = BuildProfileFromVocab(DefaultWav2Vec2Vocab());
          source = "default_after_rejected_sidecar";
        }
      } else {
        profile = BuildProfileFromVocab(DefaultWav2Vec2Vocab());
        source = "default";
      }
    } catch (const std::bad_alloc&) {
      throw;
    } catch (...) {
      profile = BuildProfileFromVocab(DefaultWav2Vec2Vocab());
      source = "default_after_parse_error";
    }
  }

  LogAlignmentDebug(
      "vocab profile: source=%s size=%zu blank=%d unk=%d delim=%d case=%d frame=%.3f",
      source,
      profile.vocab.size(),
      static_cast<int>(profile.blankId),
      static_cast<int>(profile.unkId),
      static_cast<int>(profile.wordDelimiterId),
      static_cast<int>(profile.caseMode),
      profile.frameSeconds);

  return profile;
}

namespace {

static bool TryLookupToken(
    const AlignmentVocabProfile& profile,
    const std::string& token,
    int32_t* out_id) {
  auto it = profile.vocab.find(token);
  if (it != profile.vocab.end()) {
    *out_id = it->second;
    return true;
  }
  if (profile.caseMode == CaseMode::kLower || profile.caseMode == CaseMode::kNone) {
    const std::string lower = Utf8LowerEnUs(token);
    if (lower != token) {
      it = profile.vocab.find(lower);
      if (it != profile.vocab.end()) {
        *out_id = it->second;
        return true;
      }
    }
  }
  if (profile.caseMode == CaseMode::kUpper || profile.caseMode == CaseMode::kNone) {
    const std::string upper = Utf8UpperEnUs(token);
    if (upper != token) {
      it = profile.vocab.find(upper);
      if (it != profile.vocab.end()) {
        *out_id = it->second;
        return true;
      }
    }
  }
  return false;
}

}  // namespace

BuiltTokens BuildTokens(
    const std::string& text_utf8,
    const AlignmentVocabProfile& profile) {
  BuiltTokens out;
  int32_t current_word = -1;
  bool in_word = false;
  size_t skipped = 0;
  size_t idx = 0;

  auto flush_word_boundary = [&]() {
    if (!in_word) {
      return;
    }
    in_word = false;
    if (profile.wordDelimiterId >= 0 && !out.ids.empty() &&
        out.wordIndex.back() >= 0) {
      out.ids.push_back(profile.wordDelimiterId);
      out.wordIndex.push_back(-1);
      out.display.push_back("|");
    }
  };

  while (idx < text_utf8.size()) {
    char32_t c = 0;
    if (!Utf8DecodeOne(text_utf8, idx, c)) {
      throw std::runtime_error("Invalid UTF-8 in alignment text");
    }
    if (IsUnicodeWhitespace(c)) {
      flush_word_boundary();
      continue;
    }
    char32_t normalized = c;
    if (c == 0x2019u || c == 0x0060u || c == 0x00B4u) {
      normalized = '\'';
    }
    std::string token;
    Utf8Append(token, normalized);

    if (!in_word) {
      current_word += 1;
      in_word = true;
    }

    int32_t id = 0;
    std::string display = token;
    if (TryLookupToken(profile, token, &id)) {
      // Prefer the case that matched the vocab for display when possible.
      if (profile.caseMode == CaseMode::kLower) {
        display = Utf8LowerEnUs(token);
      } else if (profile.caseMode == CaseMode::kUpper) {
        display = Utf8UpperEnUs(token);
      }
    } else {
      // Unknown character: skip (do not emit blank) so CTC target stays tight.
      ++skipped;
      continue;
    }

    out.ids.push_back(id);
    out.wordIndex.push_back(current_word);
    out.display.push_back(std::move(display));
  }

  // Drop trailing delimiter if we emitted one after the last word.
  if (!out.ids.empty() && out.wordIndex.back() < 0) {
    out.ids.pop_back();
    out.wordIndex.pop_back();
    out.display.pop_back();
  }

  LogAlignmentDebug(
      "BuildTokens: text_len=%zu tokens=%zu words=%d skipped=%zu delim=%d",
      text_utf8.size(),
      out.ids.size(),
      current_word + 1,
      skipped,
      static_cast<int>(profile.wordDelimiterId));

  return out;
}

namespace {

static std::vector<float> ResampleLinear(
    const std::vector<float>& input,
    int32_t sourceSampleRate,
    int32_t targetSampleRate) {
  if (input.empty() || sourceSampleRate <= 0 || targetSampleRate <= 0) {
    return {};
  }
  if (sourceSampleRate == targetSampleRate) {
    return input;
  }
  size_t outputLength = std::max<size_t>(
      1,
      static_cast<size_t>(std::floor(static_cast<double>(input.size()) * targetSampleRate / sourceSampleRate)));
  std::vector<float> output(outputLength, 0.0f);
  const double ratio = static_cast<double>(sourceSampleRate) / targetSampleRate;
  for (size_t i = 0; i < outputLength; ++i) {
    double srcPos = static_cast<double>(i) * ratio;
    size_t left = static_cast<size_t>(std::floor(srcPos));
    size_t right = std::min(left + 1, input.size() - 1);
    double frac = srcPos - static_cast<double>(left);
    float leftVal = input[std::min(left, input.size() - 1)];
    float rightVal = input[right];
    output[i] = static_cast<float>(leftVal + (rightVal - leftVal) * frac);
  }
  return output;
}

static std::vector<float> NormalizeAudio(const std::vector<float>& input) {
  if (input.empty()) {
    return input;
  }
  double sum = 0.0;
  for (float v : input) {
    sum += v;
  }
  const double mean = sum / input.size();
  double variance = 0.0;
  for (float v : input) {
    const double centered = v - mean;
    variance += centered * centered;
  }
  variance /= input.size();
  const double stdv = std::sqrt(std::max(variance, 1e-12));
  std::vector<float> out(input.size(), 0.0f);
  for (size_t i = 0; i < input.size(); ++i) {
    out[i] = static_cast<float>((input[i] - mean) / stdv);
  }
  return out;
}

static std::vector<std::vector<float>> LogSoftmax(
    const std::vector<float>& logitsFlat,
    int32_t frames,
    int32_t vocabSize) {
  if (frames <= 0 || vocabSize <= 0) {
    return {};
  }
  std::vector<std::vector<float>> out(frames, std::vector<float>(vocabSize, 0.0f));
  for (int32_t t = 0; t < frames; ++t) {
    int32_t rowOffset = t * vocabSize;
    float rowMax = -INFINITY;
    for (int32_t v = 0; v < vocabSize; ++v) {
      rowMax = std::max(rowMax, logitsFlat[rowOffset + v]);
    }
    double sumExp = 0.0;
    for (int32_t v = 0; v < vocabSize; ++v) {
      sumExp += std::exp(static_cast<double>(logitsFlat[rowOffset + v] - rowMax));
    }
    double logDenom = rowMax + std::log(std::max(sumExp, 1e-12));
    for (int32_t v = 0; v < vocabSize; ++v) {
      out[t][v] = static_cast<float>(logitsFlat[rowOffset + v] - logDenom);
    }
  }
  return out;
}

#if defined(SHERPA_ONNX_HAS_ORT_C_API)

// One process-lifetime ONNX Runtime environment, shared by every alignment session (like the OCR
// engines'): creating an OrtEnv is cheap but it owns the global thread pools and logging, so
// sessions neither create nor release their own. Sessions, the models, are per engine.
struct OrtEnvHolder {
  const OrtApi* api = nullptr;
  OrtEnv* env = nullptr;
  OrtAllocator* allocator = nullptr;
};

static OrtEnvHolder& ProcessOrtEnv() {
  static std::mutex mutex;
  static OrtEnvHolder holder;
  std::lock_guard<std::mutex> lock(mutex);
  if (holder.env == nullptr) {
    const OrtApi* api = ResolveOrtApiForAlignment();
    OrtEnv* env = nullptr;
    CheckOrtStatus(api,
                   api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "sherpa-onnx-ctc-align", &env),
                   "CreateEnv failed");
    OrtAllocator* allocator = nullptr;
    CheckOrtStatus(api, api->GetAllocatorWithDefaultOptions(&allocator),
                   "GetAllocatorWithDefaultOptions failed");
    holder.api = api;
    holder.allocator = allocator;
    holder.env = env;
  }
  return holder;
}

#endif  // SHERPA_ONNX_HAS_ORT_C_API


struct ExpandedTarget {
  std::vector<int32_t> ids;
  std::vector<int32_t> tokenIndices;
};

static ExpandedTarget BuildExpandedTarget(const std::vector<int32_t>& tokenIds, int32_t blankId) {
  ExpandedTarget target;
  target.ids.reserve(tokenIds.size() * 2 + 1);
  target.tokenIndices.reserve(tokenIds.size() * 2 + 1);
  target.ids.push_back(blankId);
  target.tokenIndices.push_back(-1);
  for (size_t i = 0; i < tokenIds.size(); ++i) {
    target.ids.push_back(tokenIds[i]);
    target.tokenIndices.push_back(static_cast<int32_t>(i));
    target.ids.push_back(blankId);
    target.tokenIndices.push_back(-1);
  }
  return target;
}

static float SafeLogProb(const std::vector<float>& row, int32_t tokenId) {
  if (tokenId < 0 || tokenId >= static_cast<int32_t>(row.size())) {
    return -1.0e30f;
  }
  return row[tokenId];
}

static std::vector<int32_t> CtcBacktrack(
    const std::vector<std::vector<float>>& logProbs,
    const std::vector<int32_t>& expandedTarget,
    int32_t blankId) {
  const int32_t T = static_cast<int32_t>(logProbs.size());
  const int32_t S = static_cast<int32_t>(expandedTarget.size());
  if (T <= 0 || S <= 0) {
    return {};
  }
  const float kNegInf = -1.0e30f;
  std::vector<std::vector<float>> trellis(T, std::vector<float>(S, kNegInf));
  trellis[0][0] = SafeLogProb(logProbs[0], expandedTarget[0]);
  if (S > 1) {
    trellis[0][1] = SafeLogProb(logProbs[0], expandedTarget[1]);
  }
  for (int32_t t = 1; t < T; ++t) {
    for (int32_t s = 0; s < S; ++s) {
      float best = trellis[t - 1][s];
      if (s > 0) {
        best = std::max(best, trellis[t - 1][s - 1]);
      }
      if (s > 1 && expandedTarget[s] != blankId && expandedTarget[s] != expandedTarget[s - 2]) {
        best = std::max(best, trellis[t - 1][s - 2]);
      }
      if (best <= kNegInf / 2) {
        trellis[t][s] = kNegInf;
      } else {
        trellis[t][s] = best + SafeLogProb(logProbs[t], expandedTarget[s]);
      }
    }
  }
  int32_t state = (S > 1 && trellis[T - 1][S - 2] > trellis[T - 1][S - 1]) ? (S - 2) : (S - 1);
  std::vector<int32_t> path(T, 0);
  path[T - 1] = state;
  for (int32_t t = T - 1; t > 0; --t) {
    int32_t bestState = state;
    float bestScore = trellis[t - 1][state];
    if (state > 0 && trellis[t - 1][state - 1] > bestScore) {
      bestScore = trellis[t - 1][state - 1];
      bestState = state - 1;
    }
    if (state > 1 && expandedTarget[state] != blankId && expandedTarget[state] != expandedTarget[state - 2]) {
      if (trellis[t - 1][state - 2] > bestScore) {
        bestState = state - 2;
      }
    }
    state = bestState;
    path[t - 1] = state;
  }
  return path;
}

}  // namespace

#if defined(SHERPA_ONNX_HAS_ORT_C_API)

struct CtcAlignmentSession::Impl {
  OrtEnvHolder* env = nullptr;
  OrtSessionOptions* session_options = nullptr;
  OrtSession* session = nullptr;
  std::string input_name;
  std::string output_name;
  AlignmentVocabProfile profile;
  /** The provider that runs (the created attempt). */
  std::string execution_provider = "cpu";
  /** The attempt report of the session's init (ProviderLadderResult::ReportJson). */
  std::string report;
  /** Serialises the runs of this session; other sessions run in parallel. */
  std::mutex mutex;

  ~Impl() { ReleaseSession(); }

  void ReleaseSession() {
    if (session != nullptr) {
      env->api->ReleaseSession(session);
      session = nullptr;
    }
    if (session_options != nullptr) {
      env->api->ReleaseSessionOptions(session_options);
      session_options = nullptr;
    }
    input_name.clear();
    output_name.clear();
  }

  // Creates the session for one provider step (`engine_provider` as the ladder hands it over)
  // and reads its input / output names. Throws on failure.
  void Build(const std::string& model_path, const std::string& engine_provider,
             int32_t num_threads) {
    const OrtApi* api = env->api;
    const OrtProviderAttempt attempt = OrtProviderAttemptFor(engine_provider);
    CheckOrtStatus(api, api->CreateSessionOptions(&session_options),
                   "CreateSessionOptions failed");
    if (num_threads >= 1) {
      CheckOrtStatus(api, api->SetIntraOpNumThreads(session_options, num_threads),
                     "SetIntraOpNumThreads failed");
    }
    ApplyOrtProviderAttempt(api, session_options, attempt);
    CheckOrtStatus(api, api->CreateSession(env->env, model_path.c_str(), session_options, &session),
                   "CreateSession failed");
    LogOrtSessionPlacement(api, session, attempt, "alignment");

    size_t input_count = 0;
    size_t output_count = 0;
    CheckOrtStatus(api, api->SessionGetInputCount(session, &input_count),
                   "SessionGetInputCount failed");
    CheckOrtStatus(api, api->SessionGetOutputCount(session, &output_count),
                   "SessionGetOutputCount failed");
    if (input_count == 0 || output_count == 0) {
      throw std::runtime_error("Alignment model has no inputs/outputs");
    }
    char* in_name = nullptr;
    char* out_name = nullptr;
    CheckOrtStatus(api, api->SessionGetInputName(session, 0, env->allocator, &in_name),
                   "SessionGetInputName failed");
    CheckOrtStatus(api, api->SessionGetOutputName(session, 0, env->allocator, &out_name),
                   "SessionGetOutputName failed");
    input_name = in_name != nullptr ? in_name : "";
    output_name = out_name != nullptr ? out_name : "";
    if (in_name != nullptr) (void)api->AllocatorFree(env->allocator, in_name);
    if (out_name != nullptr) (void)api->AllocatorFree(env->allocator, out_name);
    if (input_name.empty() || output_name.empty()) {
      throw std::runtime_error("Alignment model has empty input/output names");
    }
  }

  std::vector<std::vector<float>> Run(const std::vector<float>& samples) {
    SHERPAONNX_INJECT_OOM("alignment", kRun);
    std::lock_guard<std::mutex> lock(mutex);
    // Off cpu a failed run is ALIGNMENT_PROVIDER_FAILED; out of memory keeps its code.
    return RunEngine("ALIGNMENT", execution_provider, [&] { return RunLocked(samples); });
  }

  std::vector<std::vector<float>> RunLocked(const std::vector<float>& samples) {
    const OrtApi* api = env->api;

    OrtMemoryInfo* memoryInfo = nullptr;
    OrtValue* inputTensor = nullptr;
    OrtValue* outputTensor = nullptr;
    OrtTensorTypeAndShapeInfo* shapeInfo = nullptr;

    auto cleanup = [&]() {
      if (shapeInfo != nullptr) {
        api->ReleaseTensorTypeAndShapeInfo(shapeInfo);
      }
      shapeInfo = nullptr;
      if (outputTensor != nullptr) {
        api->ReleaseValue(outputTensor);
      }
      outputTensor = nullptr;
      if (inputTensor != nullptr) {
        api->ReleaseValue(inputTensor);
      }
      inputTensor = nullptr;
      if (memoryInfo != nullptr) {
        api->ReleaseMemoryInfo(memoryInfo);
      }
      memoryInfo = nullptr;
    };

    try {
      CheckOrtStatus(
          api,
          api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memoryInfo),
          "CreateCpuMemoryInfo failed");

      int64_t inputShape[2] = {1, static_cast<int64_t>(samples.size())};
      CheckOrtStatus(
          api,
          api->CreateTensorWithDataAsOrtValue(
              memoryInfo,
              const_cast<float*>(samples.data()),
              samples.size() * sizeof(float),
              inputShape,
              2,
              ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
              &inputTensor),
          "CreateTensorWithDataAsOrtValue failed");

      const char* inputNames[] = {input_name.c_str()};
      const char* outputNames[] = {output_name.c_str()};
      const OrtValue* inputValues[] = {inputTensor};
      CheckOrtStatus(
          api,
          api->Run(
              session,
              nullptr,
              inputNames,
              inputValues,
              1,
              outputNames,
              1,
              &outputTensor),
          "Run failed");

      CheckOrtStatus(api, api->GetTensorTypeAndShape(outputTensor, &shapeInfo), "GetTensorTypeAndShape failed");
      size_t dimCount = 0;
      CheckOrtStatus(api, api->GetDimensionsCount(shapeInfo, &dimCount), "GetDimensionsCount failed");
      std::vector<int64_t> dims(dimCount, 0);
      if (dimCount > 0) {
        CheckOrtStatus(api, api->GetDimensions(shapeInfo, dims.data(), dimCount), "GetDimensions failed");
      }
      size_t elementCount = 0;
      CheckOrtStatus(api, api->GetTensorShapeElementCount(shapeInfo, &elementCount), "GetTensorShapeElementCount failed");
      if (elementCount == 0) {
        throw std::runtime_error("Model output tensor is empty");
      }
      float* logitsData = nullptr;
      CheckOrtStatus(api, api->GetTensorMutableData(outputTensor, reinterpret_cast<void**>(&logitsData)), "GetTensorMutableData failed");
      std::vector<float> logitsFlat(logitsData, logitsData + elementCount);

      int32_t frames = 1;
      int32_t vocabSize = static_cast<int32_t>(elementCount);
      if (dims.size() >= 3) {
        frames = std::max<int32_t>(1, static_cast<int32_t>(dims[1]));
        vocabSize = std::max<int32_t>(1, static_cast<int32_t>(dims[2]));
      } else if (dims.size() == 2) {
        frames = std::max<int32_t>(1, static_cast<int32_t>(dims[0]));
        vocabSize = std::max<int32_t>(1, static_cast<int32_t>(dims[1]));
      }
      frames = std::max<int32_t>(1, std::min<int32_t>(frames, static_cast<int32_t>(elementCount)));
      vocabSize = std::max<int32_t>(1, std::min<int32_t>(vocabSize, static_cast<int32_t>(elementCount / frames)));

      std::vector<std::vector<float>> logProbs = LogSoftmax(logitsFlat, frames, vocabSize);
      cleanup();
      return logProbs;
    } catch (...) {
      cleanup();
      throw;
    }
  }
};

#else

struct CtcAlignmentSession::Impl {
  AlignmentVocabProfile profile;
  std::string execution_provider = "cpu";
  std::string report;
};

#endif  // SHERPA_ONNX_HAS_ORT_C_API

CtcAlignmentSession::CtcAlignmentSession(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

CtcAlignmentSession::~CtcAlignmentSession() = default;

const std::string& CtcAlignmentSession::ExecutionProvider() const {
  return impl_->execution_provider;
}

const std::string& CtcAlignmentSession::ProviderReport() const { return impl_->report; }

std::shared_ptr<CtcAlignmentSession> CtcAlignmentSession::Create(
    const std::string& model_path,
    const std::string& vocab_json_utf8,
    const std::string& provider,
    int32_t num_threads,
    ProviderInfo* info) {
  if (info != nullptr) *info = ProviderInfo{};
#if !defined(SHERPA_ONNX_HAS_ORT_C_API)
  (void)model_path;
  (void)vocab_json_utf8;
  (void)provider;
  (void)num_threads;
  throw SoCodedError("ALIGNMENT_INIT_FAILED",
                     "Accurate alignment requires ONNX Runtime C API headers at build time "
                     "(onnxruntime_c_api.h).");
#else
  // Invalid options are rejected before anything is built.
  if (model_path.empty()) {
    throw SoCodedError("ALIGNMENT_OPTIONS_INVALID", "modelPath is required.");
  }
  if (num_threads < 0) {
    throw SoCodedError("ALIGNMENT_OPTIONS_INVALID", "numThreads must be an integer >= 1.");
  }
  OrtEnvHolder& env = ProcessOrtEnv();
  if (num_threads >= 1 && env.api->SetIntraOpNumThreads == nullptr) {
    throw SoCodedError("ALIGNMENT_OPTIONS_INVALID", "SetIntraOpNumThreads is unavailable.");
  }

  auto impl = std::make_unique<Impl>();
  impl->env = &env;
  impl->profile = ResolveVocabProfile(model_path, vocab_json_utf8);

  // The init attempt list (ProviderLadder.h): the caller's providers in order.
  const auto ladder = RunProviderLadder(
      provider, "alignment",
      [&](const ProviderStep& step, std::string* error) {
        (void)error;
        try {
          SHERPAONNX_INJECT_OOM("alignment", kInit);
          impl->Build(model_path, step.engine_provider, num_threads);
        } catch (...) {
          // A session created before a later check threw: the next step must not overwrite it.
          impl->ReleaseSession();
          throw;
        }
        return true;
      },
      EngineKind::kOwnSession);
  impl->report = ladder.ReportJson();
  if (info != nullptr) info->report = impl->report;
  if (!ladder.ok) {
    impl->ReleaseSession();
    // Out of memory ended the ladder: keep it a bad_alloc for the module's code.
    if (ladder.out_of_memory) throw sherpaonnx::NativeBadAlloc(ladder.error);
    // Every attempt failed: the caller's provider list is the cause, not the model.
    if (ladder.provider_failed) {
      throw std::runtime_error(ProviderFailedCode("ALIGNMENT", ladder.last_provider) + ": " +
                               ladder.error + " (execution provider " + ladder.last_provider + ")");
    }
    throw SoCodedError("ALIGNMENT_INIT_FAILED", ladder.error);
  }
  impl->execution_provider = ladder.execution_provider;
  if (info != nullptr) info->execution_provider = impl->execution_provider;
  return std::shared_ptr<CtcAlignmentSession>(new CtcAlignmentSession(std::move(impl)));
#endif
}

CtcAlignmentResult CtcAlignmentSession::Align(
    const std::string& text_utf8,
    const float* samples,
    size_t sample_count,
    int32_t source_sample_rate) {
#if !defined(SHERPA_ONNX_HAS_ORT_C_API)
  (void)text_utf8;
  (void)samples;
  (void)sample_count;
  (void)source_sample_rate;
  throw std::runtime_error(
      "Accurate alignment requires ONNX Runtime C API headers at build time (onnxruntime_c_api.h).");
#else
  const AlignmentVocabProfile& profile = impl_->profile;
  const int32_t blankId = profile.blankId;
  const BuiltTokens built = BuildTokens(text_utf8, profile);
  if (built.ids.empty()) {
#if defined(__ANDROID__)
    const size_t preview_len = std::min<size_t>(text_utf8.size(), 96);
    __android_log_print(
        ANDROID_LOG_ERROR,
        "SherpaOnnxAlignment",
        "CTC no alignable tokens: text_len=%zu vocab_size=%zu blank=%d delim=%d preview=%.96s",
        text_utf8.size(),
        profile.vocab.size(),
        static_cast<int>(blankId),
        static_cast<int>(profile.wordDelimiterId),
        text_utf8.substr(0, preview_len).c_str());
#endif
    throw std::runtime_error("Transcript has no alignable tokens for provided vocabulary");
  }

  std::vector<float> raw(samples, samples + sample_count);
  std::vector<float> mono16k =
      source_sample_rate == 16000 ? raw : ResampleLinear(raw, source_sample_rate, 16000);
  std::vector<float> normalized = NormalizeAudio(mono16k);
  if (normalized.empty()) {
    throw std::runtime_error("Audio is empty after preprocessing");
  }

  std::vector<std::vector<float>> logProbs = impl_->Run(normalized);
  if (logProbs.empty()) {
    throw std::runtime_error("Alignment model produced empty probabilities");
  }

  ExpandedTarget expanded = BuildExpandedTarget(built.ids, blankId);
  std::vector<int32_t> path = CtcBacktrack(logProbs, expanded.ids, blankId);

  std::vector<std::vector<int32_t>> frameIndicesByToken(built.ids.size());
  for (int32_t t = 0; t < static_cast<int32_t>(path.size()); ++t) {
    int32_t state = path[t];
    if (state < 0 || state >= static_cast<int32_t>(expanded.tokenIndices.size())) {
      continue;
    }
    int32_t tokenIndex = expanded.tokenIndices[state];
    int32_t tokenId = expanded.ids[state];
    if (tokenIndex >= 0 &&
        tokenIndex < static_cast<int32_t>(frameIndicesByToken.size()) &&
        tokenId != blankId) {
      frameIndicesByToken[tokenIndex].push_back(t);
    }
  }

  std::vector<AlignmentInterval> charItems;
  charItems.reserve(built.ids.size());
  // Parallel array: for each charItem, which word index it belongs to.
  std::vector<int32_t> charWordIndex;
  charWordIndex.reserve(built.ids.size());
  int32_t fallbackEndFrame = 0;
  for (size_t i = 0; i < built.ids.size(); ++i) {
    if (built.wordIndex[i] < 0) {
      // Word-delimiter emission — skip for char intervals.
      continue;
    }
    const auto& frames = frameIndicesByToken[i];
    int32_t startFrame = fallbackEndFrame;
    int32_t endFrameExclusive = fallbackEndFrame;
    if (!frames.empty()) {
      startFrame = frames.front();
      endFrameExclusive = frames.back() + 1;
      fallbackEndFrame = std::max(fallbackEndFrame, endFrameExclusive);
    }
    const double start = startFrame * profile.frameSeconds;
    const double end = std::max(start, endFrameExclusive * profile.frameSeconds);
    charItems.push_back(AlignmentInterval{built.display[i], start, end});
    charWordIndex.push_back(built.wordIndex[i]);
  }

  std::vector<AlignmentInterval> wordItems;
  if (!charItems.empty()) {
    int32_t activeWord = charWordIndex.front();
    std::string currentWord = charItems.front().text;
    double wordStart = charItems.front().start_s;
    double wordEnd = charItems.front().end_s;
    for (size_t i = 1; i < charItems.size(); ++i) {
      if (charWordIndex[i] != activeWord) {
        wordItems.push_back(AlignmentInterval{currentWord, wordStart, wordEnd});
        activeWord = charWordIndex[i];
        currentWord = charItems[i].text;
        wordStart = charItems[i].start_s;
        wordEnd = charItems[i].end_s;
      } else {
        currentWord += charItems[i].text;
        wordEnd = std::max(wordEnd, charItems[i].end_s);
      }
    }
    if (!currentWord.empty()) {
      wordItems.push_back(AlignmentInterval{currentWord, wordStart, wordEnd});
    }
  }

  CtcAlignmentResult out;
  out.words = std::move(wordItems);
  out.chars = std::move(charItems);
  return out;
#endif
}

CtcAlignmentSessionRegistry& CtcAlignmentSessionRegistry::Instance() {
  static CtcAlignmentSessionRegistry instance;
  return instance;
}

void CtcAlignmentSessionRegistry::Add(const std::string& id,
                                      std::shared_ptr<CtcAlignmentSession> session) {
  std::shared_ptr<CtcAlignmentSession> replaced;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(id);
    if (it != sessions_.end()) replaced = std::move(it->second);
    sessions_[id] = std::move(session);
  }
}

bool CtcAlignmentSessionRegistry::Lookup(const std::string& id,
                                         std::shared_ptr<CtcAlignmentSession>* session) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = sessions_.find(id);
  if (it == sessions_.end()) return false;
  if (session != nullptr) *session = it->second;
  return true;
}

void CtcAlignmentSessionRegistry::Remove(const std::string& id) {
  std::shared_ptr<CtcAlignmentSession> dropped;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(id);
    if (it == sessions_.end()) return;
    dropped = std::move(it->second);
    sessions_.erase(it);
  }
  // The session is freed here, outside the registry lock, unless a run still holds it.
}

void CtcAlignmentSessionRegistry::Clear() {
  std::unordered_map<std::string, std::shared_ptr<CtcAlignmentSession>> dropped;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    dropped.swap(sessions_);
  }
  // The sessions are freed here, outside the registry lock, unless a run still holds one.
}

}  // namespace ctc_alignment
}  // namespace sherpa_onnx
