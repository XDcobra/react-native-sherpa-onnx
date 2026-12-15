/**
 * SoInitRequest.h
 *
 * The envelope every engine init shares: how the model is chosen (initMode, modelDir, modelType,
 * modelPaths) and the quantization hint. Each platform bridge only converts what the caller sent
 * into an OptionMap (Android JavaMapToOptionMap, iOS the codegen struct / SoOptionMapFromDictionary)
 * and calls the feature's Resolve*Init, which calls ParseSoInitRequest once. The feature scalars
 * (numThreads, provider, thresholds, ...) are rows of the feature's option table
 * (SoInitOptionTable.h), read from the same OptionMap. Header-only.
 *
 * Rules (the same on both platforms): every string is trimmed and a blank one is unset; an unset
 * initMode is auto; any other initMode than "auto" or "custom" is kInvalidOption; a modelPaths
 * entry with a blank value is dropped; keys the envelope does not know are ignored.
 */

#ifndef SHERPA_ONNX_SO_INIT_REQUEST_H
#define SHERPA_ONNX_SO_INIT_REQUEST_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitScalars.h"

#include <map>
#include <optional>
#include <string>

namespace sherpaonnx {

/** The envelope keys (the TS names); a feature's option keys are these plus its row keys. */
inline constexpr const char* kSoInitEnvelopeKeys[] = {"initMode", "modelDir", "modelType", "quantization",
                                                       "modelPaths"};

enum class SoInitMode {
  kAuto,    // detect the model in modelDir
  kCustom,  // the caller names the model type and its paths (modelPaths)
};

struct SoInitRequest {
  SoInitMode initMode = SoInitMode::kAuto;
  std::optional<std::string> modelDir;
  /** As sent ("auto" stays a string; the feature maps it through its model-kind table). */
  std::optional<std::string> modelType;
  /** Passed through to the model detection of an auto init. */
  std::optional<std::string> quantization;
  /** Trimmed keys and values; blank values dropped. */
  std::map<std::string, std::string> modelPaths;
};

/**
 * `options` carries initMode / modelDir / modelType / quantization (and the feature scalars,
 * ignored here); `modelPaths` is the path map (it may be empty). kInvalidOption naming the key
 * on a wrongly typed value, an unknown initMode or a non-string path.
 */
inline SoInitError ParseSoInitRequest(const OptionMap& options, const OptionMap& modelPaths, SoInitRequest* out) {
  OptionReader r(options);
  SoInitRequest q;
  const std::optional<std::string> mode = so_init::TrimmedOrUnset(r.str("initMode"));
  q.modelDir = so_init::TrimmedOrUnset(r.str("modelDir"));
  q.modelType = so_init::TrimmedOrUnset(r.str("modelType"));
  q.quantization = so_init::TrimmedOrUnset(r.str("quantization"));
  if (!r.ok()) return SoInitError::Invalid(r.errorKey(), r.error());
  if (mode.has_value()) {
    if (*mode == "custom") {
      q.initMode = SoInitMode::kCustom;
    } else if (*mode != "auto") {
      return SoInitError::Invalid("initMode", "option 'initMode' must be 'auto' or 'custom'");
    }
  }
  OptionReader pr(modelPaths);
  for (const auto& entry : modelPaths) {
    const std::optional<std::string> path = so_init::TrimmedOrUnset(pr.str(entry.first));
    if (path.has_value()) q.modelPaths[entry.first] = *path;
  }
  if (!pr.ok()) return SoInitError::Invalid("modelPaths", "modelPaths: " + pr.error());
  *out = std::move(q);
  return {};
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_INIT_REQUEST_H
