/**
 * What the sherpa-onnx prebuilt the SDK links can do, as compile-time facts.
 * This is the ONE place that knows: the rest of the SDK (the provider
 * pre-check and the provider string handed to sherpa-onnx engines in
 * ort/ProviderLadder.h) reads CurrentSherpaBuildFacts().
 *
 * The facts come from the prebuilt tag: Gradle (Android) and the podspec (iOS)
 * pass SHERPA_ONNX_PREBUILT_VERSION_CODE = major * 10000 + minor * 100 + patch of
 * `sherpa-onnx-<platform>-v<major>.<minor>.<patch>-<n>` (0 = unknown, which is
 * the conservative answer). When a newer prebuilt carries a change, set the
 * constant of that change below to the first version that has it.
 *
 * The SDK's own ONNX Runtime sessions do not depend on these facts.
 */
#pragma once

namespace sherpa_onnx {

#ifndef SHERPA_ONNX_PREBUILT_VERSION_CODE
#define SHERPA_ONNX_PREBUILT_VERSION_CODE 0
#endif

/**
 * First prebuilt whose sherpa-onnx checks the Android API level at run time
 * (`nnapi` below API 27 falls back there). The android-21 prebuilts before it
 * compile NNAPI out, so `nnapi` never attaches in a sherpa engine.
 */
inline constexpr int kFirstPrebuiltWithNnapi = 20004;
/** First prebuilt whose `coreml:<file>` keys reach ONNX Runtime (sherpa-onnx provider options). */
inline constexpr int kFirstPrebuiltWithCoreMlOptions = 20004;
/** First prebuilt that forwards `nnapi:<file>` / `xnnpack:<file>` keys. */
inline constexpr int kFirstPrebuiltWithNnapiXnnpackOptions = 20004;

struct SherpaBuildFacts {
  /** `nnapi` can attach in a sherpa engine. */
  bool nnapi = false;
  /** `coreml:<file>` keys are applied by sherpa engines. */
  bool coreml_options = false;
  /** `nnapi:<file>` / `xnnpack:<file>` keys are applied by sherpa engines. */
  bool nnapi_xnnpack_options = false;
};

/** The facts of the linked prebuilt; tests may override them. */
SherpaBuildFacts CurrentSherpaBuildFacts();
void SetSherpaBuildFactsForTesting(const SherpaBuildFacts& facts);
void ClearSherpaBuildFactsForTesting();

}  // namespace sherpa_onnx
