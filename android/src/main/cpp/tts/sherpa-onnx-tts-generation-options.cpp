#include "sherpa-onnx-tts-generation-options.h"

#include "sherpa-onnx-tts-codes.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "init/SoInitScalars.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace sherpaonnx {
namespace {

TtsGenerationError Error(const char* code, std::string message) { return {code, std::move(message)}; }

TtsGenerationError Invalid(const std::string& message) { return Error(kTtsCodes.invalidArgument, message); }

bool KindSupportsNumSteps(TtsModelKind kind) {
  return kind == TtsModelKind::kSupertonic || kind == TtsModelKind::kZipvoice || kind == TtsModelKind::kPocket;
}

bool KindNeedsVoiceCloneForNumSteps(TtsModelKind kind) {
  return kind == TtsModelKind::kZipvoice || kind == TtsModelKind::kPocket;
}

/** The model type policy: which options a model type honors (public codes, no aliases). */
TtsGenerationError CheckPolicy(const TtsGenerationOptions& g, TtsModelKind kind, TtsGenerationMode mode) {
  const std::string type = TtsModelKindToString(kind);
  const bool live = mode == TtsGenerationMode::kLivePipeline;
  if (live && g.hasVoiceClone() && kind != TtsModelKind::kPocket) {
    return Error(kTtsPipelineVoiceCloneUnsupported, "Voice cloning in pipeline mode is only supported for Pocket TTS");
  }
  if (g.applyNumSteps) {
    if (!KindSupportsNumSteps(kind)) {
      return Error(kTtsNumStepsUnsupported,
                   "numSteps is not supported for model type \"" + type + "\". Supported: supertonic, zipvoice, pocket.");
    }
    if (KindNeedsVoiceCloneForNumSteps(kind) && !g.hasVoiceClone()) {
      return Error(kTtsNumStepsRequiresVoiceClone,
                   "numSteps for \"" + type + "\" requires voiceClone.referenceAudio (referenceAudioBufferId).");
    }
  }
  if (live) return {};
  if (g.hasVoiceClone()) {
    if (kind != TtsModelKind::kZipvoice && kind != TtsModelKind::kPocket) {
      return Error(kTtsErrorGenerate, "Reference audio is only supported for Zipvoice and Pocket TTS.");
    }
    if (kind == TtsModelKind::kZipvoice && so_init::Trimmed(g.referenceText).empty()) {
      return Error(kTtsErrorGenerate, "Zipvoice voice cloning requires non-empty referenceText.");
    }
  } else if (kind == TtsModelKind::kPocket) {
    return Error(kTtsErrorGenerate, "Pocket TTS requires reference audio for voice cloning. Pass voiceClone in options.");
  }
  return {};
}

}  // namespace

std::string TtsExtraNumberText(double value) {
  if (value == std::trunc(value) && std::fabs(value) < 1e15) {
    char whole[32];
    std::snprintf(whole, sizeof(whole), "%.0f", value);
    return value == 0.0 ? "0" : whole;
  }
  char text[40];
  for (int precision = 6; precision <= 17; ++precision) {
    std::snprintf(text, sizeof(text), "%.*g", precision, value);
    if (std::strtod(text, nullptr) == value) break;
  }
  return text;
}

TtsGenerationError ResolveTtsGenerationOptions(const OptionMap& options, const OptionMap& extra, TtsModelKind kind,
                                               TtsGenerationMode mode, TtsGenerationOptions* out) {
  TtsGenerationOptions g;
  OptionReader r(options);
  g.sid = r.int32("sid").value_or(TtsInitDefaults::kSid);
  g.speed = r.float32("speed").value_or(TtsInitDefaults::kSpeed);
  if (const std::optional<float> silence = r.float32("silenceScale"); silence.has_value()) {
    g.silenceScale = *silence;
    g.silenceScaleSet = true;
  }
  if (const std::optional<int32_t> steps = r.int32("numSteps"); steps.has_value()) {
    g.numSteps = *steps;
    g.applyNumSteps = true;
  }
  const std::optional<std::string> lang = so_init::TrimmedOrUnset(r.str("lang"));
  g.referenceAudioBufferId = so_init::TrimmedOrUnset(r.str("referenceAudioBufferId")).value_or("");
  g.referenceText = r.str("referenceText").value_or("");
  if (!r.ok()) return Invalid(r.error());
  // The ranges (the same silenceScale range as the init): speed > 0, numSteps >= 1.
  if (!(g.speed > 0.0f)) return Invalid(option_rule::OutOfRange("speed"));
  if (g.silenceScaleSet &&
      (g.silenceScale < TtsInitDefaults::kSilenceScaleMin || g.silenceScale > TtsInitDefaults::kSilenceScaleMax)) {
    return Invalid(option_rule::OutOfRange("silenceScale"));
  }
  if (g.applyNumSteps && g.numSteps < 1) return Invalid(option_rule::OutOfRange("numSteps"));

  for (const auto& entry : extra) {
    const OptionValue& v = entry.second;
    const std::string key = "extra." + entry.first;
    switch (v.kind) {
      case OptionValue::Kind::kString:
        g.extra[entry.first] = v.s;
        break;
      case OptionValue::Kind::kNumber:
        if (!std::isfinite(v.n)) return Invalid(option_rule::NotFinite(key));
        g.extra[entry.first] = TtsExtraNumberText(v.n);
        break;
      case OptionValue::Kind::kBool:
        g.extra[entry.first] = v.b ? "true" : "false";
        break;
      case OptionValue::Kind::kUnsupported:
        return Invalid(option_rule::Named(key) + " must be a string, a number or a boolean");
    }
  }
  if (lang.has_value()) g.extra["lang"] = *lang;

  if (TtsGenerationError policy = CheckPolicy(g, kind, mode); policy.failed()) return policy;
  *out = std::move(g);
  return {};
}

std::optional<VoiceCloneOptions> MakeTtsVoiceCloneOptions(const TtsGenerationOptions& g, float engineSilenceScale) {
  if (!g.hasVoiceClone() && g.extra.empty() && !g.applyNumSteps && !g.silenceScaleSet && !g.hasPhonemeInput()) {
    return std::nullopt;
  }
  VoiceCloneOptions vo;
  vo.reference_text = g.referenceText;
  vo.num_steps = g.numSteps;
  vo.apply_num_steps = g.applyNumSteps;
  vo.silence_scale = g.silenceScaleSet ? g.silenceScale : engineSilenceScale;
  vo.apply_silence_scale = g.silenceScaleSet;
  vo.extra = g.extra;
  vo.phoneme_codepoints = g.phonemeCodepoints;
  vo.tokens = g.tokens;
  return vo;
}

}  // namespace sherpaonnx
