#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace so {

enum class BpeEncoding { ByteLevel, Metaspace };

struct BpeTokenizerPolicy {
  const char* name;
  BpeEncoding encoding = BpeEncoding::ByteLevel;
  // A fixed vocabulary validates the exact size, merge count, and added-token tail.
  int32_t vocabSize = 0;
  int32_t mergeCount = 0;
  int32_t specialMin = 0;
  int32_t specialMax = 0;
};

class SoBpeTokenizer {
 public:
  SoBpeTokenizer();
  ~SoBpeTokenizer();
  SoBpeTokenizer(SoBpeTokenizer&&) noexcept;
  SoBpeTokenizer& operator=(SoBpeTokenizer&&) noexcept;

  static SoBpeTokenizer Load(const std::string& path, BpeTokenizerPolicy policy);

  bool empty() const;
  int32_t TokenId(const std::string& token) const;
  std::vector<int32_t> Encode(const std::string& text) const;
  std::string Decode(const std::vector<int32_t>& ids) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace so
