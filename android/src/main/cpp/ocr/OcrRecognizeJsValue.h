#pragma once

#include "OcrTypes.h"
#include "SoValue.h"

#include <string>

namespace sherpa_onnx {
namespace ocr {

/**
 * The JS-facing result of a successful recognize, as one so::Value (the one place that decides
 * its keys; Android and iOS convert it with the generic converters, nothing is listed twice):
 *
 * - always: `family`, `spanCount` (int, the number of spans; the spans themselves stay in the
 *   text buffer and are never turned into nodes here), `raw`, `instructionSpec` (may be empty),
 *   `elements` (array, may be empty; per element `kind`, `frameIndex`, and when present `quad`
 *   (8 numbers), `utf16Start` / `utf16End`, `headingLevel`, `checked`);
 * - VLM families only (IsOcrVlmFamily): `stopReason`, `complete`;
 * - `content` `{ format, value, language? }` when the result has content.
 *
 * The cost is O(elements + content): never O(spans). The result is taken by rvalue: its large
 * texts (`raw_utf8`, the content value) are moved into the value, not copied; the caller does not
 * read them afterwards (the spans and elements stay untouched).
 */
so::Value BuildOcrRecognizeSuccessValue(const std::string& family, OcrResult&& result);

}  // namespace ocr
}  // namespace sherpa_onnx
