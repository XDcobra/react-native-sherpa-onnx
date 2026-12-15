#include "sherpa-onnx-kws-init.h"

#include "init/SoRequiredPaths.h"

#include <string>
#include <utility>
#include <vector>

namespace sherpaonnx {

SoInitError ResolveKwsInit(const OptionMap& options, const OptionMap& /* modelPaths */, KwsEngineConfig* out) {
  KwsEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kKwsInitRows, options, &config, &deferred); e.failed()) return e;

  // A missing required path is an option the caller can fix: the same as the TS validation.
  std::vector<std::string> missing;
  if (config.encoder.empty()) missing.push_back("encoder");
  if (config.decoder.empty()) missing.push_back("decoder");
  if (config.joiner.empty()) missing.push_back("joiner");
  if (config.tokens.empty()) missing.push_back("tokens");
  if (config.keywordsFile.empty()) missing.push_back("keywords");
  if (!missing.empty()) {
    return SoInitError::Invalid(missing.front(), FormatMissingRequiredKeys("keyword spotting", "options", missing));
  }
  *out = std::move(config);
  return {};
}

bool KwsEngineConfigInvariants(const KwsEngineConfig& config, std::string* error) {
  const char* broken = nullptr;
  if (config.encoder.empty()) broken = "an encoder path";
  else if (config.decoder.empty()) broken = "a decoder path";
  else if (config.joiner.empty()) broken = "a joiner path";
  else if (config.tokens.empty()) broken = "a tokens path";
  else if (config.keywordsFile.empty()) broken = "a keywords path";
  else if (config.numTrailingBlanks < 0) broken = "numTrailingBlanks >= 0";
  else if (config.maxActivePaths < 1) broken = "maxActivePaths >= 1";
  else if (config.numThreads < 1) broken = "numThreads >= 1";
  else if (config.provider.empty()) broken = "a provider";
  if (broken != nullptr) {
    *error = std::string("Keyword spotting engine config breaks an invariant (") + broken + ")";
    return false;
  }
  return true;
}

}  // namespace sherpaonnx
