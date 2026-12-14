#include "sherpa-onnx-tts-init.h"

#include "init/SoInitRequest.h"
#include "init/SoRequiredPaths.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-tts-accepts-text.h"
#include "sherpa-onnx-tts-lexicon.h"
#include "sherpa-onnx-validate-tts.h"

#include <cmath>
#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {
namespace {

// The message of a ZipVoice pack without a vocoder (the detection says the same for an auto init).
constexpr const char* kZipvoiceDistillMessage =
    "TTS: Zipvoice distill variant (no vocoder) is not supported. Use a full Zipvoice model with vocoder or add "
    "vocos_24khz.onnx separately (modelPaths.vocoder).";

constexpr const char* kUpdateKeys[] = {"noiseScale", "noiseScaleW", "lengthScale"};

/** The path validation of a resolved config: the missing keys as the shared message (a custom init's paths are an option: invalid). */
SoInitError MissingPaths(TtsModelKind kind, const TtsModelPaths& paths, const std::string& context,
                         const char* key, SoInitErrorKind errorKind) {
  const TtsValidationResult validation = ValidateTtsPaths(kind, paths, context);
  if (validation.ok) return {};
  return SoInitError::Of(errorKind, key,
                         FormatMissingRequiredKeys(TtsModelKindDisplayName(kind), context, validation.missingRequired));
}

}  // namespace

SoInitError ResolveTtsInit(const OptionMap& options, const OptionMap& modelPaths, TtsEngineConfig* out) {
  SoInitRequest envelope;
  if (SoInitError e = ParseSoInitRequest(options, modelPaths, &envelope); e.failed()) return e;
  TtsEngineConfig config;
  SoInitDeferred deferred = 0;
  if (SoInitError e = ReadInitRows(kTtsInitRows, options, &config, &deferred); e.failed()) return e;

  const bool custom = envelope.initMode == SoInitMode::kCustom;
  const bool autoType = !envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType);
  TtsModelKind kind = TtsModelKind::kUnknown;
  if (!autoType) {
    kind = ParseTtsModelType(*envelope.modelType);
    if (kind == TtsModelKind::kUnknown) {
      return SoInitError::Invalid("modelType", "option 'modelType' must be " + TtsModelKindChoices() +
                                                   (custom ? "" : " (or auto)"));
    }
  }
  const bool hasLexicon = !config.lexicon.empty();
  const bool hasLanguage = !config.lexiconLanguageId.empty();

  if (custom) {
    if (autoType) {
      return SoInitError::Invalid("modelType", "a custom init needs a concrete modelType: " + TtsModelKindChoices());
    }
    if (envelope.modelPaths.empty()) return SoInitError::Invalid("modelPaths", "a custom init needs modelPaths");
    // A custom init names its lexicon in modelPaths; the pack options are for the auto init.
    if (hasLanguage) {
      return SoInitError::Invalid("lexiconLanguageId", "option 'lexiconLanguageId' is only supported for initMode auto");
    }
    if (hasLexicon) {
      return SoInitError::Invalid("lexicon",
                                  "option 'lexicon' is only supported for initMode auto; use modelPaths.lexicon");
    }
    TtsModelPaths paths;
    FillTtsModelPathsFromStringMap(envelope.modelPaths, paths);
    // A distill pack has no vocoder: said before the generic missing-keys message.
    if (kind == TtsModelKind::kZipvoice && !paths.encoder.empty() && !paths.decoder.empty() && paths.vocoder.empty()) {
      return SoInitError::Invalid("modelPaths", kZipvoiceDistillMessage);
    }
    if (SoInitError e = MissingPaths(kind, paths, "modelPaths", "modelPaths", SoInitErrorKind::kInvalidOption); e.failed()) return e;
    config.paths = std::move(paths);
    config.modelDir = "custom";
    config.detectedModels.push_back({TtsModelKindToString(kind), "custom"});
  } else {
    if (!envelope.modelDir.has_value()) return SoInitError::Invalid("modelDir", "an auto init needs modelDir");
    if (hasLexicon && hasLanguage) {
      return SoInitError::Invalid("lexicon", "lexicon and lexiconLanguageId cannot be combined");
    }
    if (hasLexicon && !autoType) {
      // The kind is known before any file is read: the lexicon is checked first.
      const std::string invalid = ValidateExplicitTtsLexicon(kind, config.lexicon);
      if (!invalid.empty()) return SoInitError::Invalid("lexicon", invalid);
    }
    const TtsDetectResult detect = DetectTtsModel(envelope.modelDir, std::nullopt,
                                                  autoType ? "auto" : TtsModelKindToString(kind),
                                                  envelope.quantization.value_or(""));
    if (!detect.ok || detect.selectedKind == TtsModelKind::kUnknown) {
      return SoInitError::Of(SoInitErrorKind::kDetect, "modelDir",
                             detect.error.empty() ? "no TTS model detected in " + *envelope.modelDir : detect.error);
    }
    kind = detect.selectedKind;
    TtsModelPaths paths = detect.paths;
    if (hasLexicon) {
      // An explicit lexicon replaces what the pack ships: no detection, no language id. A given
      // modelType was checked against it above, before any file was read; only a detected kind is checked here.
      if (autoType) {
        const std::string invalid = ValidateExplicitTtsLexicon(kind, config.lexicon);
        if (!invalid.empty()) return SoInitError::Invalid("lexicon", invalid);
      }
      paths.lexicon = config.lexicon;
    } else {
      const std::string resolved = ResolveTtsLexiconPaths(kind, detect.lexiconLanguages, config.lexiconLanguageId);
      if (!resolved.empty()) {
        paths.lexicon = resolved;
      } else if (hasLanguage) {
        return SoInitError::Invalid("lexiconLanguageId", "lexiconLanguageId '" + config.lexiconLanguageId +
                                                             "' not found in detected lexiconLanguages");
      }
    }
    if (SoInitError e = MissingPaths(kind, paths, *envelope.modelDir, "modelDir", SoInitErrorKind::kModel); e.failed()) return e;
    config.paths = std::move(paths);
    config.modelDir = *envelope.modelDir;
    config.detectedModels = detect.detectedModels;
  }

  config.kind = kind;
  // Zipvoice runs with one thread: its three models next to each other set the peak memory.
  if (kind == TtsModelKind::kZipvoice) config.numThreads = TtsInitDefaults::kZipvoiceNumThreads;
  // acceptsText is decided here, once: it reads the ONNX metadata of a VITS model without a lexicon
  // (file I/O, no ONNX Runtime session), which is intentional (the same call decides it on both
  // platforms before any engine is released). An unreadable model counts as having no character
  // frontend; the wrapper logs why at init and does not retry.
  config.acceptsText = TtsAcceptsText(kind, config.paths.lexicon, config.paths.ttsModel, &config.acceptsTextReadError);
  config.requestOptions = options;
  config.requestModelPaths = modelPaths;
  *out = std::move(config);
  return {};
}

SoInitError ResolveTtsParamsUpdate(const TtsEngineConfig& current, const OptionMap& overrides, TtsEngineConfig* out) {
  OptionMap options = current.requestOptions;
  for (const char* key : kUpdateKeys) {
    const auto it = overrides.find(key);
    if (it == overrides.end()) {
      options.erase(key);
      continue;
    }
    if (it->second.kind != OptionValue::Kind::kNumber) {
      return SoInitError::Invalid(key, option_rule::WrongType(key, "a number"));
    }
    // NaN keeps the value the engine runs with.
    if (std::isnan(it->second.n)) continue;
    options[key] = it->second;
  }
  return ResolveTtsInit(options, current.requestModelPaths, out);
}

}  // namespace sherpaonnx
