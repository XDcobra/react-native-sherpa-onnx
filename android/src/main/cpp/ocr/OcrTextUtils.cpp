#include "../common/Utf8.h"
#include "OcrTextUtils.h"

#include <cstdint>

namespace sherpa_onnx {
namespace ocr {

int Utf8ToUtf16Length(const std::string& utf8) {
  return sherpaonnx::Utf16Length(utf8);
}

}  // namespace ocr
}  // namespace sherpa_onnx
