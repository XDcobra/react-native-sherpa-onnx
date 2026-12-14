#ifndef SHERPA_ONNX_VALIDATE_ONLINE_STT_H
#define SHERPA_ONNX_VALIDATE_ONLINE_STT_H

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-kinds.inc.h"
#include "sherpa-onnx-validate-custom-types.h"
#include <string>
#include <vector>

namespace sherpaonnx {

SO_DEFINE_MODEL_KIND(OnlineSttModelKind, OnlineStt, ONLINE_STT)

struct OnlineSttModelPaths {
  std::string encoder;
  std::string decoder;
  std::string joiner;
  std::string tokens;
  /** Single ONNX for zipformer2_ctc / nemo_ctc / tone_ctc streaming models. */
  std::string model;
  /** BPE vocabulary for hotwords tokenization (sentencepiece export bpe.vocab). Optional. */
  std::string bpeVocab;
  /** QNN context binaries (transducer, nemo_transducer); when set, they replace the ONNX files. */
  SttQnnPaths qnn;
};

struct OnlineSttValidationResult {
  bool ok = true;
  std::vector<std::string> missingRequired;
  std::string error;
};

OnlineSttValidationResult ValidateOnlineSttPaths(
    OnlineSttModelKind kind,
    const OnlineSttModelPaths& paths,
    const std::string& contextLabel
);

std::vector<CustomPathFieldSpec> GetOnlineSttPathRequirements(OnlineSttModelKind kind);

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_VALIDATE_ONLINE_STT_H
