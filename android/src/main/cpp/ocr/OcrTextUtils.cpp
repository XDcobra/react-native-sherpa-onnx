#include "../common/Utf8.h"
#include "OcrTextUtils.h"

#include <cstdint>
#include <string_view>

namespace sherpa_onnx {
namespace ocr {

int Utf8ToUtf16Length(const std::string& utf8) {
  return sherpaonnx::Utf16Length(utf8);
}

void StripTrailingDecoderTokens(std::string& text, bool strip_start_token) {
  constexpr std::string_view eos = "</s>";
  constexpr std::string_view bos = "<s>";
  auto ends_with = [&](std::string_view token) {
    return text.size() >= token.size() &&
           text.compare(text.size() - token.size(), token.size(), token) == 0;
  };
  while (true) {
    if (!text.empty() && text.back() == '\0') {
      text.pop_back();
    } else if (ends_with(eos)) {
      text.resize(text.size() - eos.size());
    } else if (strip_start_token && ends_with(bos)) {
      text.resize(text.size() - bos.size());
    } else {
      break;
    }
  }
}

}  // namespace ocr
}  // namespace sherpa_onnx
