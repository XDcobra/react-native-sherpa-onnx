#pragma once

/**
 * The QNN part of the speech recognizers' sherpa-onnx config: the only place that knows which
 * family struct of cxx::OfflineModelConfig / cxx::OnlineModelConfig holds the qnn_config. Shared
 * by the offline and the streaming wrapper (auto-detected and custom paths alike).
 */

#include <vector>

#include "ort/ProviderLadder.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-stt-qnn.h"
#include "sherpa-onnx-validate-online-stt.h"
#include "sherpa-onnx/c-api/cxx-api.h"

namespace sherpaonnx {

/**
 * Sets the family's qnn_config for `kind` from the QNN role group: backend_lib and system_lib
 * (the library names of ort/QnnRuntime.h the app ships), context_binary (the kind's roles in
 * sherpa-onnx's order, joined with ','), htp_perf_mode false. The ONNX model slots are left
 * empty: sherpa-onnx selects its QNN implementation by the context binaries. A NeMo transducer
 * also gets model_type "nemo_transducer" (sherpa-onnx picks its NeMo QNN class by it).
 * No-op for an empty group or a kind without a QNN path.
 */
void ApplyQnnModelConfig(SttModelKind kind, const SttQnnPaths& qnn,
                         sherpa_onnx::cxx::OfflineModelConfig* config);
void ApplyQnnModelConfig(OnlineSttModelKind kind, const SttQnnPaths& qnn,
                         sherpa_onnx::cxx::OnlineModelConfig* config);

/**
 * The model facts of the provider pre-check (ort/ProviderLadder.h) for these paths: empty for ONNX
 * files; for a QNN set required provider "qnn" and a reader that asks the QNN System API, once and
 * only when the pre-check needs it, about exactly the context binaries the config will hold.
 */
sherpa_onnx::ModelFacts SttQnnModelFacts(const std::vector<SttQnnRole>& roles, const SttQnnPaths& qnn);

/** Sets htp_perf_mode on the family's qnn_config (per attempt: the config is reused). */
void SetQnnHtpPerfMode(SttModelKind kind, bool on, sherpa_onnx::cxx::OfflineModelConfig* config);
void SetQnnHtpPerfMode(OnlineSttModelKind kind, bool on, sherpa_onnx::cxx::OnlineModelConfig* config);

}  // namespace sherpaonnx
