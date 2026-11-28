#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ImageTypes.h"
#include "../textbuffer/TxtStructure.h"
#include "../fileio/SeekableSource.h"

namespace sherpa_onnx {
namespace document {

inline constexpr const char* kErrArchiveDisabled = "DOCUMENT_ARCHIVE_DISABLED";
inline constexpr const char* kErrLexborDisabled = "DOCUMENT_LEXBOR_DISABLED";
inline constexpr const char* kErrUnsupportedFormat = "DOCUMENT_UNSUPPORTED_FORMAT";
inline constexpr const char* kErrDrm = "DOCUMENT_DRM";
inline constexpr const char* kErrOpenFailed = "DOCUMENT_OPEN_FAILED";
inline constexpr const char* kErrNoText = "DOCUMENT_NO_TEXT";
inline constexpr const char* kErrNoImages = "DOCUMENT_NO_IMAGES";
inline constexpr const char* kErrInvalidArgument = "DOCUMENT_INVALID_ARGUMENT";
inline constexpr const char* kErrCancelled = "DOCUMENT_CANCELLED";
inline constexpr const char* kErrParseFailed = "DOCUMENT_PARSE_FAILED";

inline constexpr int kMaxArchiveEntries = 10000;
inline constexpr int64_t kMaxEntryBytes = 64LL * 1024 * 1024;
inline constexpr int64_t kMaxUncompressedBytes = 512LL * 1024 * 1024;

enum class DocFormat {
  Unknown = 0,
  Epub,
  Fb2,
  Cbz,
  Cbr,
  Mobi,
  Pdf,
};

inline const char* FormatName(DocFormat f) {
  switch (f) {
    case DocFormat::Epub: return "epub";
    case DocFormat::Fb2: return "fb2";
    case DocFormat::Cbz: return "cbz";
    case DocFormat::Cbr: return "cbr";
    case DocFormat::Mobi: return "mobi";
    case DocFormat::Pdf: return "pdf";
    default: return "";
  }
}

using DocumentSource = fileio::SeekableSource;

struct ExtractOptions {
  int max_side = 4096;
  /**
   * Images: false = image-only sections / comic pages (default);
   * true = also images inside text sections (EPUB), one frame per unique path.
   */
  bool all_images = false;
  /**
   * Images of comic archives (CBZ / CBR): keep the pages in the archive and
   * decode on demand (DocImageFrame::load). Other formats decode as usual.
   */
  bool lazy = false;
  std::function<bool()> is_cancelled;
  std::function<void(int done, int total, const char* phase)> on_progress;
};

struct DocSection {
  int section_index = 0;
  std::string href;
  std::string kind;  // "text" | "image"
};

struct DocTextSpan {
  int utf16_start = 0;
  int utf16_end = 0;
  std::string level = "block";
  int section_index = 0;
  std::string href;
};

struct ExtractTextResult {
  bool ok = false;
  std::string error_code;
  std::string error_message;
  std::string text;
  std::string format;
  std::vector<DocSection> sections;
  std::vector<DocSection> image_only_sections;
  std::vector<DocTextSpan> spans;
  /** Reading structure (EPUB only; null for other formats). */
  std::shared_ptr<TxtStructure> structure;
};

struct DocImageFrame {
  sherpa_onnx::image::RgbFrame rgb;  // empty when `load` is set
  int section_index = 0;
  std::string href;
  int page_number = 0;  // 1-based comic display index; 0 unset
  /**
   * Lazy extraction: reads the frame's encoded bytes (thread-safe; keeps its
   * archive open). `expected_*` is the decoded size from the headers, 0 = unknown.
   */
  std::function<bool(std::vector<uint8_t>* bytes, std::string* err_code,
                     std::string* err_message)>
      load;
  int expected_width = 0;
  int expected_height = 0;
};

struct ExtractImagesResult {
  bool ok = false;
  std::string error_code;
  std::string error_message;
  std::string format;
  std::vector<DocImageFrame> frames;
};

inline bool Cancelled(const ExtractOptions& o) {
  return o.is_cancelled && o.is_cancelled();
}

inline void Progress(const ExtractOptions& o, int done, int total,
                     const char* phase) {
  if (o.on_progress) {
    o.on_progress(done, total, phase);
  }
}

}  // namespace document
}  // namespace sherpa_onnx
