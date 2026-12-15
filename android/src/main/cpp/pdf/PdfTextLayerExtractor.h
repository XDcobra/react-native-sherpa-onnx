#pragma once

#include "PdfTypes.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sherpa_onnx {
namespace pdf {

// PDFium exposes both UTF-16 strings and indexed character values (which may
// already be full scalars). Consume a low surrogate only when it completes a pair.
template <typename Index, typename Read>
uint32_t ReadPdfScalar(Index& i, Index count, Read read) {
  const uint32_t cp = read(i);
  if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < count) {
    const uint32_t lo = read(i + 1);
    if (lo >= 0xdc00 && lo < 0xe000) {
      ++i;
      return 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
    }
  }
  return (cp >= 0xd800 && cp < 0xe000) || cp > 0x10ffff ? 0xfffd : cp;
}

enum class PdfTextLayout {
  /** One line per text line, joined by "\n" (default). */
  kLines,
  /**
   * Reading text: paragraphs, headings, one section per page and the book's
   * contents (see PdfStructureBuilder.h). A page without text becomes a
   * section with only its page block, so scan-only PDFs succeed too
   * (`pages_with_text == 0`).
   */
  kParagraphs,
};

struct ExtractOptions {
  /** Empty = all pages. Otherwise 1-based page indices. */
  std::vector<int> pages;
  /** User or owner password. Empty = none. */
  std::string password;
  PdfTextLayout layout = PdfTextLayout::kLines;
  std::function<bool()> is_cancelled;
  std::function<void(int done, int total, const char* phase)> on_progress;
};

/**
 * Extract digital PDF text layer into UTF-16 text + spatial spans.
 * When PDFium is not compiled in, returns PDF_PDFIUM_DISABLED.
 */
PdfTextLayerResult ExtractPdfTextLayer(
    const PdfSource& src,
    const ExtractOptions& options = {});

}  // namespace pdf
}  // namespace sherpa_onnx
