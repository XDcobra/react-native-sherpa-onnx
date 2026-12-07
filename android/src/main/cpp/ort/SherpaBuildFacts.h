/**
 * What the sherpa-onnx prebuilt the SDK links can do, as separate, explicit
 * facts. This is the ONE place that knows: the rest of the SDK (the provider
 * pre-check and the provider string handed to sherpa-onnx engines in
 * ort/ProviderLadder.h) reads CurrentSherpaBuildFacts().
 *
 * The build passes two strings (Gradle through CMake on Android, the podspec on iOS):
 * - SHERPA_ONNX_PREBUILT_VERSION: the version of the prebuilt tag
 *   (`sherpa-onnx-<platform>-v<version>`, e.g. `2.0.1-2`; "" when unknown). The
 *   facts a version implies are in DeriveSherpaBuildFacts.
 * - SHERPA_ONNX_BUILD_FACTS: an explicit list that replaces the derived facts,
 *   for a locally built AAR or xcframework (Gradle property `sherpaOnnxBuildFacts`
 *   or the environment variable `SHERPA_ONNX_BUILD_FACTS`; the podspec reads the
 *   environment variable). Comma separated names of SherpaBuildFacts fields, or
 *   `none`; "" (unset) keeps the derived facts.
 *
 * The SDK's own ONNX Runtime sessions do not depend on these facts.
 */
#pragma once

#include <string>
#include <string_view>

#include "ort/CoreMlConfig.h"

#ifndef SHERPA_ONNX_PREBUILT_VERSION
#define SHERPA_ONNX_PREBUILT_VERSION ""
#endif
#ifndef SHERPA_ONNX_BUILD_FACTS
#define SHERPA_ONNX_BUILD_FACTS ""
#endif

namespace sherpa_onnx {

/**
 * First prebuilt whose sherpa-onnx checks the Android API level at run time
 * (UP-1: `nnapi` below API 27 falls back there). The android-21 prebuilts before
 * it compile NNAPI out, so `nnapi` never attaches in a sherpa engine. Assumes the
 * change is upstream before 2.0.4; a prebuilt with the change as a patch file
 * says so through SHERPA_ONNX_BUILD_FACTS.
 */
inline constexpr int kFirstPrebuiltWithNnapiRuntimeCheck = 20004;
/** First prebuilt whose `coreml:<file>` keys reach ONNX Runtime (#4353), same assumption. */
inline constexpr int kFirstPrebuiltWithCoreMlOptions = 20004;
// The forwarding of `nnapi:<file>` / `xnnpack:<file>` keys (UP-2) is in no prebuilt
// version yet: only SHERPA_ONNX_BUILD_FACTS sets it. Add a constant here once a
// released prebuilt carries it.

struct SherpaBuildFacts {
  /** `nnapi_runtime_check`: `nnapi` can attach in a sherpa engine (UP-1). */
  bool nnapi_runtime_check = false;
  /** `coreml_options`: sherpa engines apply the keys of `coreml:<file>` (#4353). */
  bool coreml_options = false;
  /** `nnapi_xnnpack_options`: sherpa engines apply the keys of `nnapi:<file>` / `xnnpack:<file>` (UP-2). */
  bool nnapi_xnnpack_options = false;
  /** `qnn`: this sherpa-onnx build has QNN compiled in (`SHERPA_ONNX_ENABLE_QNN`). */
  bool qnn = false;
  /**
   * `qnn_engine_config`: the sherpa-onnx C API this SDK links forwards a QNN configuration
   * (backend library, context binary). Without it, a sherpa engine given `qnn` starts its
   * QNN path with an empty backend library and crashes the process.
   */
  bool qnn_engine_config = false;

  bool operator==(const SherpaBuildFacts& o) const {
    return nnapi_runtime_check == o.nnapi_runtime_check && coreml_options == o.coreml_options &&
           nnapi_xnnpack_options == o.nnapi_xnnpack_options && qnn == o.qnn &&
           qnn_engine_config == o.qnn_engine_config;
  }
};

/** `2.0.1-2` -> 20001 (major * 10000 + minor * 100 + patch); 0 when it is not `x.y.z...`. */
int SherpaPrebuiltVersionCode(std::string_view version);

/**
 * The facts of a build: from the prebuilt `version`, or exactly the names in
 * `facts_override` when it is set (not empty). QNN comes from a version only for
 * Android arm64, the one ABI the release prebuilts build with QNN. An unknown name
 * in the override is ignored and named in `*problem`.
 */
SherpaBuildFacts DeriveSherpaBuildFacts(std::string_view version, std::string_view facts_override,
                                        HostPlatform platform, bool arm64,
                                        std::string* problem = nullptr);

/** The facts of the linked prebuilt; tests may override them. */
SherpaBuildFacts CurrentSherpaBuildFacts();
void SetSherpaBuildFactsForTesting(const SherpaBuildFacts& facts);
void ClearSherpaBuildFactsForTesting();

}  // namespace sherpa_onnx
