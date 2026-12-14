/**
 * SoInitRequest.h
 *
 * The envelope every engine init shares: how the model is chosen (initMode, modelDir, modelType,
 * modelPaths) and the quantization hint. Each platform bridge only converts what the caller sent
 * into an OptionMap (Android JavaMapToOptionMap, iOS SoOptionMapFromDictionary / the codegen
 * struct) and calls the feature's Resolve*Init, which calls ParseSoInitRequest once. The feature
 * scalars (numThreads, provider, thresholds, ...) stay in the feature's own request, filled from
 * the same OptionMap through the option table (SoInitOptionTable.h). Header-only.
 *
 * Rules (the same on both platforms): every string is trimmed and a blank one is unset; an empty
 * initMode is "auto"; any other initMode than "auto" or "custom" is an error; a modelPaths entry
 * with a blank value is dropped; keys the envelope does not know are ignored.
 */

#ifndef SHERPA_ONNX_SO_INIT_REQUEST_H
#define SHERPA_ONNX_SO_INIT_REQUEST_H

#include "OptionMap.h"
#include "init/SoInitScalars.h"

#include <map>
#include <optional>
#include <string>

namespace sherpaonnx {

struct SoInitRequest {
  /** "auto" (detect in modelDir) or "custom" (modelPaths). */
  std::string initMode = "auto";
  std::optional<std::string> modelDir;
  /** As sent ("auto" stays a string; the feature maps it through its model-kind table). */
  std::optional<std::string> modelType;
  /** Passed through to the model detection of an auto init. */
  std::optional<std::string> quantization;
  /** Trimmed keys and values; blank values dropped. */
  std::map<std::string, std::string> modelPaths;

  bool isCustom() const { return initMode == "custom"; }
};

/**
 * `options` carries initMode / modelDir / modelType / quantization (and the feature scalars,
 * ignored here); `modelPaths` is the path map (it may be empty). False with `*error` set on a
 * wrongly typed value of a known key, an unknown initMode or a non-string path.
 */
inline bool ParseSoInitRequest(const OptionMap& options, const OptionMap& modelPaths, SoInitRequest* out,
                               std::string* error) {
  OptionReader r(options);
  SoInitRequest q;
  const std::optional<std::string> mode = so_init::TrimmedOrUnset(r.str("initMode"));
  q.modelDir = so_init::TrimmedOrUnset(r.str("modelDir"));
  q.modelType = so_init::TrimmedOrUnset(r.str("modelType"));
  q.quantization = so_init::TrimmedOrUnset(r.str("quantization"));
  if (!r.ok()) {
    if (error) *error = r.error();
    return false;
  }
  if (mode.has_value()) {
    if (*mode != "auto" && *mode != "custom") {
      if (error) *error = "option 'initMode' must be 'auto' or 'custom'";
      return false;
    }
    q.initMode = *mode;
  }
  OptionReader pr(modelPaths);
  for (const auto& entry : modelPaths) {
    const std::optional<std::string> path = so_init::TrimmedOrUnset(pr.str(entry.first));
    if (path.has_value()) q.modelPaths[entry.first] = *path;
  }
  if (!pr.ok()) {
    if (error) *error = "modelPaths: " + pr.error();
    return false;
  }
  *out = std::move(q);
  return true;
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_INIT_REQUEST_H
