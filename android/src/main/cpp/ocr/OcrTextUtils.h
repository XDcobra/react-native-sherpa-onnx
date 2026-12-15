#pragma once

#include <string>

namespace sherpa_onnx {
namespace ocr {

/** UTF-8 → UTF-16 code unit count (BMP + surrogate pairs). */
int Utf8ToUtf16Length(const std::string& utf8);

/** Remove decoder padding and trailing EOS tokens while preserving body markup. */
void StripTrailingDecoderTokens(std::string& text, bool strip_start_token = false);

}  // namespace ocr
}  // namespace sherpa_onnx
