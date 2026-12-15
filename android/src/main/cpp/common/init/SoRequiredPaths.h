/**
 * SoRequiredPaths.h
 *
 * One message shape for "these required model paths are missing", used by every validate-*.cpp
 * and engine wrapper, so the wording is the same on both platforms and no bridge pre-checks the
 * keys on its own. Header-only.
 */

#ifndef SHERPA_ONNX_SO_REQUIRED_PATHS_H
#define SHERPA_ONNX_SO_REQUIRED_PATHS_H

#include <string>
#include <string_view>
#include <vector>

namespace sherpaonnx {

/**
 * "<subject>: missing required paths in <context>: key1, key2". `subject` is the display name of
 * the model kind (its row in the model kind table: "Silero VAD", "Zipformer Transducer"),
 * `context` the model directory of an auto init or "modelPaths" for a custom one.
 */
inline std::string FormatMissingRequiredKeys(std::string_view subject, std::string_view context,
                                             const std::vector<std::string>& missingKeys) {
  std::string out;
  out.reserve(subject.size() + context.size() + 40);
  out.append(subject).append(": missing required paths in ").append(context).append(": ");
  for (size_t i = 0; i < missingKeys.size(); ++i) {
    if (i > 0) out += ", ";
    out += missingKeys[i];
  }
  return out;
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_REQUIRED_PATHS_H
