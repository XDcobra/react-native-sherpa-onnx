#include "DocVlmTokenizer.h"

namespace sherpa_onnx::ocr::doc_vlm {

DocVlmTokenizer::DocVlmTokenizer() = default;
DocVlmTokenizer::~DocVlmTokenizer() = default;
DocVlmTokenizer::DocVlmTokenizer(DocVlmTokenizer&&) noexcept = default;
DocVlmTokenizer& DocVlmTokenizer::operator=(DocVlmTokenizer&&) noexcept = default;

DocVlmTokenizer DocVlmTokenizer::Load(const std::string& path) {
  constexpr so::BpeTokenizerPolicy policy{"DocVlmTokenizer", so::BpeEncoding::ByteLevel, 100352, 100000, 100256, 100351};
  DocVlmTokenizer result;
  result.tokenizer_ = so::SoBpeTokenizer::Load(path, policy);
  return result;
}

bool DocVlmTokenizer::empty() const {
  return tokenizer_.empty();
}

int32_t DocVlmTokenizer::TokenId(const std::string& token) const {
  return tokenizer_.TokenId(token);
}

std::vector<int32_t> DocVlmTokenizer::Encode(const std::string& text) const {
  return tokenizer_.Encode(text);
}

std::string DocVlmTokenizer::Decode(const std::vector<int32_t>& ids) const {
  return tokenizer_.Decode(ids);
}

}  // namespace sherpa_onnx::ocr::doc_vlm
