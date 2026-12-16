#include "PaddleocrVlTokenizer.h"

namespace sherpa_onnx::ocr::paddleocr_vl {

PaddleocrVlTokenizer::PaddleocrVlTokenizer() = default;
PaddleocrVlTokenizer::~PaddleocrVlTokenizer() = default;
PaddleocrVlTokenizer::PaddleocrVlTokenizer(PaddleocrVlTokenizer&&) noexcept = default;
PaddleocrVlTokenizer& PaddleocrVlTokenizer::operator=(PaddleocrVlTokenizer&&) noexcept = default;

PaddleocrVlTokenizer PaddleocrVlTokenizer::Load(const std::string& path) {
  constexpr so::BpeTokenizerPolicy policy{"PaddleocrVlTokenizer", so::BpeEncoding::Metaspace};
  PaddleocrVlTokenizer result;
  result.tokenizer_ = so::SoBpeTokenizer::Load(path, policy);
  return result;
}

bool PaddleocrVlTokenizer::empty() const {
  return tokenizer_.empty();
}

int32_t PaddleocrVlTokenizer::TokenId(const std::string& token) const {
  return tokenizer_.TokenId(token);
}

std::vector<int32_t> PaddleocrVlTokenizer::Encode(const std::string& text) const {
  return tokenizer_.Encode(text);
}

std::string PaddleocrVlTokenizer::Decode(const std::vector<int32_t>& ids) const {
  return tokenizer_.Decode(ids);
}

}  // namespace sherpa_onnx::ocr::paddleocr_vl
