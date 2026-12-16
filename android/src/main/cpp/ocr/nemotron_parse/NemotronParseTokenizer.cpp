#include "NemotronParseTokenizer.h"

namespace sherpa_onnx::ocr::nemotron_parse {

NemotronParseTokenizer::NemotronParseTokenizer() = default;
NemotronParseTokenizer::~NemotronParseTokenizer() = default;
NemotronParseTokenizer::NemotronParseTokenizer(NemotronParseTokenizer&&) noexcept = default;
NemotronParseTokenizer& NemotronParseTokenizer::operator=(NemotronParseTokenizer&&) noexcept = default;

NemotronParseTokenizer NemotronParseTokenizer::Load(const std::string& path) {
  constexpr so::BpeTokenizerPolicy policy{"NemotronParseTokenizer"};
  NemotronParseTokenizer result;
  result.tokenizer_ = so::SoBpeTokenizer::Load(path, policy);
  return result;
}

bool NemotronParseTokenizer::empty() const {
  return tokenizer_.empty();
}

int32_t NemotronParseTokenizer::TokenId(const std::string& token) const {
  return tokenizer_.TokenId(token);
}

std::vector<int32_t> NemotronParseTokenizer::Encode(const std::string& text) const {
  return tokenizer_.Encode(text);
}

std::string NemotronParseTokenizer::Decode(const std::vector<int32_t>& ids) const {
  return tokenizer_.Decode(ids);
}

}  // namespace sherpa_onnx::ocr::nemotron_parse
