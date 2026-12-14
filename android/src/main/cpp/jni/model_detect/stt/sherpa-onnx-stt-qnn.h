#ifndef SHERPA_ONNX_STT_QNN_H
#define SHERPA_ONNX_STT_QNN_H

/**
 * The QNN context-binary roles of the speech recognizers: which binaries each model kind takes and
 * in which order. One table, used by the path validation, the provider pre-check (the SoC of
 * exactly these files) and the config builder (qnn_config.context_binary). The order is the order
 * in which sherpa-onnx v2.0.4 splits `context_binary` (the qnn/<family>-model-qnn.cc files):
 *
 * | Kind                                                | Context binaries, in order       |
 * | --------------------------------------------------- | -------------------------------- |
 * | sense_voice, zipformer_ctc, nemo_ctc                | model                            |
 * | paraformer                                          | encoder, predictor, decoder      |
 * | transducer, nemo_transducer (offline and streaming) | encoder, decoder, joiner         |
 * | whisper, moonshine                                  | encoder, decoder                 |
 *
 * Other kinds have no QNN path in sherpa-onnx.
 */

#include <string>
#include <vector>

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-validate-online-stt.h"

namespace sherpaonnx {

enum class SttQnnRole { kModel, kEncoder, kPredictor, kDecoder, kJoiner };

/** The kind's context binaries in sherpa-onnx's order; empty for a kind without a QNN path. */
const std::vector<SttQnnRole>& SttQnnRoles(SttModelKind kind);
const std::vector<SttQnnRole>& OnlineSttQnnRoles(OnlineSttModelKind kind);

/** sherpa-onnx builds the kind with `provider == "qnn"` (the tables above are not empty). */
bool SttHasQnnPath(SttModelKind kind);
bool OnlineSttHasQnnPath(OnlineSttModelKind kind);

/** The customConfig key of a role: qnnModel, qnnEncoder, qnnPredictor, qnnDecoder, qnnJoiner. */
const char* SttQnnRoleKey(SttQnnRole role);
/** The file name of a role in a pack: model.bin, encoder.bin, predictor.bin, decoder.bin, joiner.bin. */
const char* SttQnnRoleFileName(SttQnnRole role);

const std::string& SttQnnRolePath(const SttQnnPaths& paths, SttQnnRole role);
std::string& SttQnnRolePath(SttQnnPaths& paths, SttQnnRole role);

/** The paths of `roles`, in that order (the value of qnn_config.context_binary, split). */
std::vector<std::string> SttQnnContextBinaries(const std::vector<SttQnnRole>& roles,
                                               const SttQnnPaths& paths);

/**
 * The set-level check of a QNN path set (no file access): the kind has a QNN path, no ONNX model
 * key is set next to it (`onnxKeysSet`), only the kind's roles are set, every role and the tokens
 * are there. `label` names the kind in the message ("STT SenseVoice"). Missing keys go to
 * `missing`; returns "" when the set is complete, else the message.
 */
std::string CheckSttQnnSet(const std::string& label, const std::vector<SttQnnRole>& roles,
                           const SttQnnPaths& paths, const std::vector<std::string>& onnxKeysSet,
                           bool hasTokens, std::vector<std::string>* missing);

/**
 * Every context binary of `roles` is an existing regular file. sherpa-onnx treats a context
 * binary path that does not exist as "build one from the model library and save it there"; the
 * SDK never lets it reach that branch. Returns "" or the message naming the key and the path.
 */
std::string CheckSttQnnFiles(const std::vector<SttQnnRole>& roles, const SttQnnPaths& paths);

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_STT_QNN_H
