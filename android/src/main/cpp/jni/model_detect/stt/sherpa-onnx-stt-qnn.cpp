#include "sherpa-onnx-stt-qnn.h"

#include <sys/stat.h>

#include <algorithm>

namespace sherpaonnx {

namespace {

const std::vector<SttQnnRole> kNone;
const std::vector<SttQnnRole> kSingle = {SttQnnRole::kModel};
const std::vector<SttQnnRole> kParaformer = {SttQnnRole::kEncoder, SttQnnRole::kPredictor,
                                             SttQnnRole::kDecoder};
const std::vector<SttQnnRole> kTransducer = {SttQnnRole::kEncoder, SttQnnRole::kDecoder,
                                             SttQnnRole::kJoiner};
const std::vector<SttQnnRole> kEncoderDecoder = {SttQnnRole::kEncoder, SttQnnRole::kDecoder};
const SttQnnRole kAllRoles[] = {SttQnnRole::kModel, SttQnnRole::kEncoder, SttQnnRole::kPredictor,
                                SttQnnRole::kDecoder, SttQnnRole::kJoiner};

}  // namespace

const std::vector<SttQnnRole>& SttQnnRoles(SttModelKind kind) {
    switch (kind) {
        case SttModelKind::kSenseVoice:
        case SttModelKind::kZipformerCtc:
        case SttModelKind::kNemoCtc:
            return kSingle;
        case SttModelKind::kParaformer:
            return kParaformer;
        case SttModelKind::kTransducer:
        case SttModelKind::kNemoTransducer:
            return kTransducer;
        case SttModelKind::kWhisper:
        case SttModelKind::kMoonshine:
            return kEncoderDecoder;
        default:
            return kNone;
    }
}

const std::vector<SttQnnRole>& OnlineSttQnnRoles(OnlineSttModelKind kind) {
    switch (kind) {
        case OnlineSttModelKind::kTransducer:
        case OnlineSttModelKind::kNemoTransducer:
            return kTransducer;
        default:
            return kNone;
    }
}

bool SttHasQnnPath(SttModelKind kind) { return !SttQnnRoles(kind).empty(); }
bool OnlineSttHasQnnPath(OnlineSttModelKind kind) { return !OnlineSttQnnRoles(kind).empty(); }

const char* SttQnnRoleKey(SttQnnRole role) {
    switch (role) {
        case SttQnnRole::kModel: return "qnnModel";
        case SttQnnRole::kEncoder: return "qnnEncoder";
        case SttQnnRole::kPredictor: return "qnnPredictor";
        case SttQnnRole::kDecoder: return "qnnDecoder";
        case SttQnnRole::kJoiner: return "qnnJoiner";
    }
    return "";
}

const char* SttQnnRoleFileName(SttQnnRole role) {
    switch (role) {
        case SttQnnRole::kModel: return "model.bin";
        case SttQnnRole::kEncoder: return "encoder.bin";
        case SttQnnRole::kPredictor: return "predictor.bin";
        case SttQnnRole::kDecoder: return "decoder.bin";
        case SttQnnRole::kJoiner: return "joiner.bin";
    }
    return "";
}

const std::string& SttQnnRolePath(const SttQnnPaths& p, SttQnnRole role) {
    switch (role) {
        case SttQnnRole::kModel: return p.model;
        case SttQnnRole::kEncoder: return p.encoder;
        case SttQnnRole::kPredictor: return p.predictor;
        case SttQnnRole::kDecoder: return p.decoder;
        case SttQnnRole::kJoiner: return p.joiner;
    }
    return p.model;
}

std::string& SttQnnRolePath(SttQnnPaths& p, SttQnnRole role) {
    return const_cast<std::string&>(SttQnnRolePath(static_cast<const SttQnnPaths&>(p), role));
}

std::vector<std::string> SttQnnContextBinaries(const std::vector<SttQnnRole>& roles,
                                               const SttQnnPaths& paths) {
    std::vector<std::string> out;
    out.reserve(roles.size());
    for (SttQnnRole r : roles) out.push_back(SttQnnRolePath(paths, r));
    return out;
}

std::string CheckSttQnnSet(const std::string& label, const std::vector<SttQnnRole>& roles,
                           const SttQnnPaths& paths, const std::vector<std::string>& onnxKeysSet,
                           bool hasTokens, std::vector<std::string>* missing) {
    if (roles.empty()) {
        return label + ": sherpa-onnx has no QNN path for this model type (the qnn* keys are for "
                       "sense_voice, zipformer_ctc, nemo_ctc, paraformer, transducer, "
                       "nemo_transducer, whisper and moonshine)";
    }
    std::string roleKeys;
    for (SttQnnRole r : roles) {
        if (!roleKeys.empty()) roleKeys += ", ";
        roleKeys += SttQnnRoleKey(r);
    }
    if (!onnxKeysSet.empty()) {
        std::string keys;
        for (const std::string& k : onnxKeysSet) {
            if (!keys.empty()) keys += ", ";
            keys += k;
        }
        return label + ": QNN context binaries (" + roleKeys +
               ") and ONNX model files (" + keys + ") cannot be mixed";
    }
    for (SttQnnRole r : kAllRoles) {
        if (SttQnnRolePath(paths, r).empty()) continue;
        if (std::find(roles.begin(), roles.end(), r) == roles.end()) {
            if (r == SttQnnRole::kModel &&
                std::find(roles.begin(), roles.end(), SttQnnRole::kPredictor) != roles.end()) {
                return label + ": a QNN paraformer is three context binaries (" + roleKeys +
                       "); sherpa-onnx takes no single model.bin for it";
            }
            return label + ": " + SttQnnRoleKey(r) + " is not a context binary of this model type (" +
                   roleKeys + ")";
        }
    }
    std::vector<std::string> absent;
    for (SttQnnRole r : roles) {
        if (SttQnnRolePath(paths, r).empty()) absent.push_back(SttQnnRoleKey(r));
    }
    if (!hasTokens) absent.push_back("tokens");
    if (absent.empty()) return "";
    std::string msg = label + ": missing required files for its QNN context binaries: ";
    for (size_t i = 0; i < absent.size(); ++i) {
        if (i > 0) msg += ", ";
        msg += absent[i];
    }
    if (missing) missing->insert(missing->end(), absent.begin(), absent.end());
    return msg;
}

std::string CheckSttQnnFiles(const std::vector<SttQnnRole>& roles, const SttQnnPaths& paths) {
    for (SttQnnRole r : roles) {
        const std::string& p = SttQnnRolePath(paths, r);
        struct stat st;
        if (p.empty() || stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
            return std::string(SttQnnRoleKey(r)) + " is not an existing file: '" + p +
                   "' (a QNN context binary must exist; sherpa-onnx would try to build one there)";
        }
        if (p.find(',') != std::string::npos) {
            return std::string(SttQnnRoleKey(r)) + " contains a ',' (" + p +
                   "): sherpa-onnx splits the context binaries at ','";
        }
    }
    return "";
}

}  // namespace sherpaonnx
