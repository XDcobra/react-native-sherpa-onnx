#include "sherpa-onnx-validate-punctuation.h"

#include "init/SoRequiredPaths.h"

#include <cstddef>

namespace sherpaonnx {
namespace {

}  // namespace

PunctuationValidationResult ValidatePunctuationPaths(
    PunctuationModelKind kind,
    const PunctuationModelPaths& paths,
    const std::string& modelDir
) {
    PunctuationValidationResult result;
    switch (kind) {
        case PunctuationModelKind::kCtTransformer:
            if (paths.ct_transformer.empty()) {
                result.missingRequired.push_back("ct_transformer");
            }
            break;
        case PunctuationModelKind::kCnnBilstm:
            if (paths.cnn_bilstm.empty()) {
                result.missingRequired.push_back("cnn_bilstm");
            }
            if (paths.bpe_vocab.empty()) {
                result.missingRequired.push_back("bpe_vocab");
            }
            break;
        default:
            result.ok = false;
            result.error = "Punctuation: unknown model kind";
            return result;
    }

    if (!result.missingRequired.empty()) {
        result.ok = false;
        result.error = FormatMissingRequiredKeys(PunctuationModelKindDisplayName(kind), modelDir, result.missingRequired);
    }
    return result;
}

std::vector<CustomPathFieldSpec> GetPunctuationPathRequirements(
    PunctuationModelKind kind
) {
    switch (kind) {
        case PunctuationModelKind::kCtTransformer:
            return {{"ct_transformer", true}};
        case PunctuationModelKind::kCnnBilstm:
            return {{"cnn_bilstm", true}, {"bpe_vocab", true}};
        default:
            return {};
    }
}

}  // namespace sherpaonnx
