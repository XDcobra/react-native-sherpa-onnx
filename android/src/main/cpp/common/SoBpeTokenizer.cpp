#include "SoBpeTokenizer.h"

#include "SoJson.h"
#include "Utf8.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace so {
namespace {

constexpr const char* kU2581 = "\xE2\x96\x81";  // ▁

struct PairHash {
  size_t operator()(const std::pair<std::string, std::string>& pair) const noexcept {
    const size_t h1 = std::hash<std::string>{}(pair.first);
    const size_t h2 = std::hash<std::string>{}(pair.second);
    return h1 ^ (h2 + 0x9e3779b9 + (h1 << 6) + (h1 >> 2));
  }
};

uint32_t NextCodepoint(const std::string& s, size_t& i, const char* name) {
  char32_t cp;
  if (!sherpaonnx::Utf8DecodeOne(s, i, cp)) {
    throw std::runtime_error(std::string(name) + ": invalid or truncated utf-8");
  }
  return cp;
}

std::vector<std::string> SplitCodepoints(const std::string& s, const char* name) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < s.size()) {
    const size_t start = i;
    NextCodepoint(s, i, name);
    out.emplace_back(s.substr(start, i - start));
  }
  return out;
}

bool IsWs(unsigned char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

bool IsLetter(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool IsDigit(unsigned char c) { return c >= '0' && c <= '9'; }

size_t MatchClass(const std::string& s, size_t i, bool (*pred)(unsigned char)) {
  if (i >= s.size()) return 0;
  size_t j = i;
  if (s[j] == ' ') {
    if (j + 1 < s.size() && pred(static_cast<unsigned char>(s[j + 1]))) {
      j += 2;
      while (j < s.size() && pred(static_cast<unsigned char>(s[j]))) ++j;
      return j - i;
    }
    return 0;
  }
  if (pred(static_cast<unsigned char>(s[j]))) {
    ++j;
    while (j < s.size() && pred(static_cast<unsigned char>(s[j]))) ++j;
    return j - i;
  }
  return 0;
}

size_t MatchRegexPiece(const std::string& s, size_t i) {
  static const char* kContractions[] = {"'s", "'t", "'re", "'ve", "'m", "'ll", "'d"};
  for (const char* lit : kContractions) {
    const size_t n = std::char_traits<char>::length(lit);
    if (i + n <= s.size() && s.compare(i, n, lit) == 0) return n;
  }
  if (const size_t n = MatchClass(s, i, IsLetter)) return n;
  if (const size_t n = MatchClass(s, i, IsDigit)) return n;
  auto is_other = [](unsigned char c) {
    return !IsWs(c) && !IsLetter(c) && !IsDigit(c);
  };
  if (i < s.size()) {
    size_t j = i;
    if (s[j] == ' ') {
      if (j + 1 < s.size() && is_other(static_cast<unsigned char>(s[j + 1]))) {
        j += 2;
        while (j < s.size() && is_other(static_cast<unsigned char>(s[j]))) ++j;
        return j - i;
      }
    } else if (is_other(static_cast<unsigned char>(s[j]))) {
      ++j;
      while (j < s.size() && is_other(static_cast<unsigned char>(s[j]))) ++j;
      return j - i;
    }
  }
  if (i < s.size() && IsWs(static_cast<unsigned char>(s[i]))) {
    size_t j = i;
    while (j < s.size() && IsWs(static_cast<unsigned char>(s[j]))) ++j;
    const size_t run = j - i;
    if (j == s.size() || run >= 2) {
      return j == s.size() ? run : run - 1;
    }
    return run;
  }
  return 1;
}

std::string ReplaceSpaces(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    if (c == ' ') {
      out += kU2581;
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string ByteFallbackToken(unsigned char b) {
  static const char* kHex = "0123456789ABCDEF";
  std::string out = "<0x";
  out.push_back(kHex[b >> 4]);
  out.push_back(kHex[b & 0xF]);
  out += '>';
  return out;
}

bool ParseByteFallback(const std::string& token, unsigned char* out) {
  if (token.size() != 6 || token[0] != '<' || token[1] != '0' || token[2] != 'x' ||
      token[5] != '>') {
    return false;
  }
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  const int hi = nibble(token[3]);
  const int lo = nibble(token[4]);
  if (hi < 0 || lo < 0) return false;
  *out = static_cast<unsigned char>((hi << 4) | lo);
  return true;
}


std::string ReadAll(const std::string& path, const char* name) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error(std::string(name) + ": cannot open " + path);
  std::ostringstream buf;
  buf << in.rdbuf();
  return buf.str();
}

}  // namespace

struct SoBpeTokenizer::Impl {
  explicit Impl(BpeTokenizerPolicy config) : policy(config) {}

  struct Added {
    std::string content;
    int32_t id;
  };

  BpeTokenizerPolicy policy;
  std::vector<std::string> id_to_token;
  std::unordered_map<std::string, int32_t> token_to_id;
  std::unordered_map<std::pair<std::string, std::string>, int, PairHash> merge_rank;
  std::unordered_set<int32_t> added_ids;
  std::vector<Added> added_by_len;
  int byte_to_cp[256] = {};
  std::vector<int> cp_to_byte;

  [[noreturn]] void Fail(const std::string& message) const {
    throw std::runtime_error(std::string(policy.name) + ": " + message);
  }

  bool HasFixedVocab() const { return policy.vocabSize > 0; }
  bool UsesMetaspace() const { return policy.encoding == BpeEncoding::Metaspace; }

  void SetToken(int32_t id, const std::string& token) {
    if (id < 0) Fail("negative id");
    if (static_cast<size_t>(id) >= id_to_token.size()) {
      id_to_token.resize(static_cast<size_t>(id) + 1);
    }
    id_to_token[static_cast<size_t>(id)] = token;
    token_to_id[token] = id;
  }

  std::vector<std::string> PiecesWithByteFallback(const std::string& text) const {
    std::vector<std::string> pieces;
    size_t i = 0;
    while (i < text.size()) {
      const size_t start = i;
      NextCodepoint(text, i, policy.name);
      const std::string ch = text.substr(start, i - start);
      if (token_to_id.find(ch) != token_to_id.end()) {
        pieces.push_back(ch);
      } else {
        for (size_t b = start; b < i; ++b) {
          pieces.push_back(ByteFallbackToken(static_cast<unsigned char>(text[b])));
        }
      }
    }
    return pieces;
  }

  std::string BytesToUnicode(const std::string& bytes) const {
    std::string out;
    out.reserve(bytes.size() * 2);
    for (unsigned char b : bytes) sherpaonnx::Utf8Append(out, static_cast<uint32_t>(byte_to_cp[b]));
    return out;
  }

  std::vector<std::string> Bpe(std::vector<std::string> word) const {
    if (word.size() < 2) return word;
    while (true) {
      int best_rank = 0x7fffffff;
      bool found = false;
      std::string first;
      std::string second;
      for (size_t n = 0; n + 1 < word.size(); ++n) {
        const auto it = merge_rank.find(std::make_pair(word[n], word[n + 1]));
        if (it != merge_rank.end() && it->second < best_rank) {
          best_rank = it->second;
          first = word[n];
          second = word[n + 1];
          found = true;
        }
      }
      if (!found) break;
      std::vector<std::string> next;
      next.reserve(word.size());
      for (size_t n = 0; n < word.size();) {
        if (n + 1 < word.size() && word[n] == first && word[n + 1] == second) {
          next.push_back(first + second);
          n += 2;
        } else {
          next.push_back(word[n]);
          ++n;
        }
      }
      word = std::move(next);
      if (word.size() < 2) break;
    }
    return word;
  }

  std::string PieceToBytes(const std::string& piece) const {
    std::string bytes;
    size_t i = 0;
    while (i < piece.size()) {
      const uint32_t cp = NextCodepoint(piece, i, policy.name);
      if (cp >= cp_to_byte.size() || cp_to_byte[cp] < 0) {
        Fail("piece is not byte-level");
      }
      bytes.push_back(static_cast<char>(cp_to_byte[cp]));
    }
    return bytes;
  }

  void InitByteMap() {
    std::vector<int> bs;
    bs.reserve(256);
    for (int b = '!'; b <= '~'; ++b) bs.push_back(b);
    for (int b = 161; b <= 172; ++b) bs.push_back(b);
    for (int b = 174; b <= 255; ++b) bs.push_back(b);
    std::vector<char> direct(256, 0);
    for (int b : bs) direct[static_cast<size_t>(b)] = 1;
    std::vector<int> cs = bs;
    int n = 0;
    for (int b = 0; b < 256; ++b) {
      if (!direct[static_cast<size_t>(b)]) {
        bs.push_back(b);
        cs.push_back(256 + n);
        ++n;
      }
    }
    cp_to_byte.assign(512, -1);
    for (size_t i = 0; i < bs.size(); ++i) {
      byte_to_cp[bs[i]] = cs[static_cast<size_t>(i)];
      if (cs[i] < 0 || static_cast<size_t>(cs[i]) >= cp_to_byte.size()) {
        Fail("byte map codepoint out of range");
      }
      cp_to_byte[static_cast<size_t>(cs[i])] = bs[i];
    }
  }
};

SoBpeTokenizer::SoBpeTokenizer() = default;
SoBpeTokenizer::~SoBpeTokenizer() = default;
SoBpeTokenizer::SoBpeTokenizer(SoBpeTokenizer&&) noexcept = default;
SoBpeTokenizer& SoBpeTokenizer::operator=(SoBpeTokenizer&&) noexcept = default;

bool SoBpeTokenizer::empty() const {
  return !impl_ || impl_->id_to_token.empty();
}

SoBpeTokenizer SoBpeTokenizer::Load(const std::string& path, BpeTokenizerPolicy policy) {
  const auto data = ReadAll(path, policy.name);
  JsonCursor json(data, policy.name);
  auto impl = std::make_unique<Impl>(policy);
  if (!impl->UsesMetaspace()) impl->InitByteMap();
  std::vector<char> seen;
  if (impl->HasFixedVocab()) {
    seen.resize(policy.vocabSize);
    impl->id_to_token.resize(policy.vocabSize);
    impl->token_to_id.reserve(policy.vocabSize);
    impl->merge_rank.reserve(policy.mergeCount);
  }

  // Each list or object is consumed in source order. Merge ranks depend on that order.
  auto collection = [&](char open, char close, const auto& item) {
    json.Expect(open);
    if (json.Consume(close)) return;
    do {
      item();
      if (json.Consume(close)) return;
      json.Expect(',');
    } while (true);
  };
  auto field = [&]() {
    auto key = json.ParseString();
    json.Expect(':');
    return key;
  };
  auto tokenId = [&]() {
    const auto id = json.ParseInt();
    if (id < 0 || id > std::numeric_limits<int32_t>::max()) json.Fail("token id out of range");
    return static_cast<int32_t>(id);
  };

  std::string model_type;
  bool saw_vocab = false;
  int merge_count = 0;
  std::vector<Impl::Added> added;
  collection('{', '}', [&] {
    const auto key = field();
    if (key == "added_tokens") {
      collection('[', ']', [&] {
        int32_t id = -1;
        std::string content;
        bool has_content = false;
        collection('{', '}', [&] {
          const auto sub = field();
          if (sub == "id") {
            id = tokenId();
          } else if (sub == "content") {
            content = json.ParseString();
            has_content = true;
          } else {
            json.SkipValue();
          }
        });
        if (id >= 0 && has_content &&
            (!impl->HasFixedVocab() || (id >= policy.specialMin && id <= policy.specialMax))) {
          added.push_back({std::move(content), id});
        }
      });
    } else if (key == "model") {
      collection('{', '}', [&] {
        const auto sub = field();
        if (sub == "type") {
          model_type = json.ParseString();
        } else if (sub == "vocab") {
          saw_vocab = true;
          collection('{', '}', [&] {
            auto token = field();
            const int32_t id = tokenId();
            if (impl->HasFixedVocab()) {
              if (id >= policy.vocabSize) impl->Fail("vocab id out of range");
              if (seen[id]) impl->Fail("duplicate vocab id");
              seen[id] = 1;
              impl->id_to_token[id] = token;
              impl->token_to_id.emplace(std::move(token), id);
            } else {
              impl->SetToken(id, token);
            }
          });
        } else if (sub == "merges") {
          collection('[', ']', [&] {
            std::pair<std::string, std::string> pair;
            if (impl->UsesMetaspace() && json.Peek() != '[') {
              const auto merge = json.ParseString();
              const size_t space = merge.find(' ');
              if (space == std::string::npos) json.Fail("merge pair missing space");
              pair = {merge.substr(0, space), merge.substr(space + 1)};
            } else {
              json.Expect('[');
              pair.first = json.ParseString();
              json.Expect(',');
              pair.second = json.ParseString();
              json.Expect(']');
            }
            const auto inserted = impl->merge_rank.emplace(std::move(pair), merge_count);
            if (impl->HasFixedVocab() && !inserted.second) impl->Fail("duplicate merge");
            ++merge_count;
          });
        } else {
          json.SkipValue();
        }
      });
    } else {
      json.SkipValue();
    }
  });
  if (!json.AtEnd()) json.Fail("trailing characters");

  if (model_type != "BPE") impl->Fail("model.type must be BPE");
  if (!saw_vocab) impl->Fail("missing vocab");
  if (impl->HasFixedVocab()) {
    if (std::find(seen.begin(), seen.end(), 0) != seen.end()) {
      impl->Fail("vocab size is not " + std::to_string(policy.vocabSize));
    }
    if (merge_count != policy.mergeCount) {
      impl->Fail("expected " + std::to_string(policy.mergeCount) + " merges, got " +
                 std::to_string(merge_count));
    }
    for (const auto& tok : added) {
      if (impl->id_to_token[tok.id] != tok.content) impl->Fail("added token does not match vocab tail");
    }
  } else {
    for (const auto& tok : added) {
      impl->SetToken(tok.id, tok.content);
      if (!impl->UsesMetaspace()) impl->added_ids.insert(tok.id);
    }
  }
  // An empty token can be decoded by ID, but matching it would stall Encode.
  added.erase(std::remove_if(added.begin(), added.end(), [](const Impl::Added& token) {
                return token.content.empty();
              }),
              added.end());
  std::sort(added.begin(), added.end(), [](const Impl::Added& a, const Impl::Added& b) {
    if (a.content.size() != b.content.size()) return a.content.size() > b.content.size();
    return a.content < b.content;
  });
  impl->added_by_len = std::move(added);
  SoBpeTokenizer tokenizer;
  tokenizer.impl_ = std::move(impl);
  return tokenizer;
}

int32_t SoBpeTokenizer::TokenId(const std::string& token) const {
  if (!impl_) throw std::runtime_error("OCR tokenizer: not loaded");
  const auto it = impl_->token_to_id.find(token);
  if (it == impl_->token_to_id.end()) impl_->Fail("missing token " + token);
  return it->second;
}

std::vector<int32_t> SoBpeTokenizer::Encode(const std::string& text) const {
  if (!impl_) throw std::runtime_error("OCR tokenizer: not loaded");
  std::vector<int32_t> ids;
  std::string span;
  const auto append = [&](std::vector<std::string> pieces) {
    for (const auto& piece : impl_->Bpe(std::move(pieces))) {
      const auto it = impl_->token_to_id.find(piece);
      if (it == impl_->token_to_id.end()) impl_->Fail("missing bpe piece " + piece);
      ids.push_back(it->second);
    }
  };
  const auto flush = [&]() {
    if (span.empty()) return;
    if (impl_->UsesMetaspace()) {
      append(impl_->PiecesWithByteFallback(ReplaceSpaces(span)));
    } else {
      for (size_t pos = 0; pos < span.size();) {
        const size_t length = MatchRegexPiece(span, pos);
        if (length == 0) impl_->Fail("regex made no progress");
        const auto unicode = impl_->BytesToUnicode(span.substr(pos, length));
        append(SplitCodepoints(unicode, impl_->policy.name));
        pos += length;
      }
    }
    span.clear();
  };

  for (size_t i = 0; i < text.size();) {
    const Impl::Added* matched = nullptr;
    if (!impl_->HasFixedVocab() || text[i] == '<') {
      for (const auto& token : impl_->added_by_len) {
        if (token.content.size() <= text.size() - i &&
            text.compare(i, token.content.size(), token.content) == 0) {
          matched = &token;
          break;
        }
      }
    }
    if (matched) {
      flush();
      ids.push_back(matched->id);
      i += matched->content.size();
    } else {
      span.push_back(text[i]);
      ++i;
    }
  }
  flush();
  return ids;
}

std::string SoBpeTokenizer::Decode(const std::vector<int32_t>& ids) const {
  if (!impl_) throw std::runtime_error("OCR tokenizer: not loaded");
  std::string out;
  for (int32_t id : ids) {
    if (id < 0 || static_cast<size_t>(id) >= impl_->id_to_token.size()) {
      impl_->Fail("id out of range");
    }
    const auto& token = impl_->id_to_token[id];
    if (impl_->UsesMetaspace()) {
      unsigned char byte = 0;
      if (ParseByteFallback(token, &byte)) {
        out.push_back(static_cast<char>(byte));
      } else {
        size_t start = 0;
        for (size_t pos = token.find(kU2581); pos != std::string::npos;
             pos = token.find(kU2581, start)) {
          out.append(token, start, pos - start);
          out.push_back(' ');
          start = pos + 3;
        }
        out.append(token, start, std::string::npos);
      }
    } else {
      const bool special = impl_->HasFixedVocab() ? id >= impl_->policy.specialMin
                                                 : impl_->added_ids.count(id) != 0;
      if (special) out += token;
      else out += impl_->PieceToBytes(token);
    }
  }
  return out;
}

}  // namespace so
