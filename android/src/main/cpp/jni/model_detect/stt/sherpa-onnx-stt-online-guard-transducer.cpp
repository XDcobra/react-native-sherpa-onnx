/**
 * sherpa-onnx-stt-online-guard-transducer.cpp
 *
 * Online-compatibility guard for Transducer models (Icefall + NeMo).
 *
 * Validates that encoder/decoder/joiner files exist and that the encoder
 * carries the metadata required by the upstream OnlineRecognizer to avoid
 * SHERPA_ONNX_EXIT(-1).
 *
 * GuardTransducerOfflineCompatibility is the offline counterpart: it rejects a
 * streaming encoder before the OfflineRecognizer sees it.
 *
 * Model type dispatch (Icefall only):
 *   encoder metadata "model_type" → conformer | ebranchformer | lstm |
 *   zipformer | zipformer2 | zapformer. Each sub-type has its own required metadata set.
 *
 * NeMo transducer is identified when the decoder ONNX has >1 output
 * (the prediction network carries LSTM state outputs).
 */
#include "common/SoNativeEnvLock.h"
#include "sherpa-onnx-stt-online-guard.h"

#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-ort-guard-utils.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#define SHERPA_ONNX_STT_GUARD_HAS_ORT SHERPA_ONNX_ORT_GUARD_UTILS_HAS_ORT

namespace sherpaonnx::stt::online_guard {

using namespace sherpaonnx::model_detect;
using namespace sherpaonnx::ort_guard_utils;

#if SHERPA_ONNX_STT_GUARD_HAS_ORT

namespace {

// ── Icefall sub-type guards ────────────────────────────────────────────

OnlineGuardResult GuardConformerEncoder(
    const Ort::ModelMetadata& meta,
    OrtAllocator* alloc
) {
    OnlineGuardResult out;
    out.passed = false;

    int32_t numEncoderLayers, T, decodeChunkLen, leftContext, encoderDim, padLength, cnnModuleKernel;
    if (!ReadRequiredMetadataInt32(meta, alloc, "num_encoder_layers", &numEncoderLayers, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "T", &T, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "decode_chunk_len", &decodeChunkLen, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "left_context", &leftContext, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "encoder_dim", &encoderDim, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "pad_length", &padLength, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "cnn_module_kernel", &cnnModuleKernel, &out.error)) {
        return out;
    }
    if (numEncoderLayers <= 0 || T <= 0 || decodeChunkLen <= 0 || encoderDim <= 0) {
        out.error = "conformer encoder: invalid metadata values (must be > 0)";
        return out;
    }
    out.encoderChunkFrames = T;
    out.passed = true;
    return out;
}

OnlineGuardResult GuardEbranchformerEncoder(
    const Ort::ModelMetadata& meta,
    OrtAllocator* alloc
) {
    OnlineGuardResult out;
    out.passed = false;

    int32_t decodeChunkLen, T, numHiddenLayers, hiddenSize, intermediateSize,
            csguKernelSize, mergeConvKernel, leftContextLen, numHeads, headDim;
    if (!ReadRequiredMetadataInt32(meta, alloc, "decode_chunk_len", &decodeChunkLen, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "T", &T, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "num_hidden_layers", &numHiddenLayers, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "hidden_size", &hiddenSize, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "intermediate_size", &intermediateSize, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "csgu_kernel_size", &csguKernelSize, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "merge_conv_kernel", &mergeConvKernel, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "left_context_len", &leftContextLen, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "num_heads", &numHeads, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "head_dim", &headDim, &out.error)) {
        return out;
    }
    if (numHiddenLayers <= 0 || hiddenSize <= 0 || T <= 0 || decodeChunkLen <= 0) {
        out.error = "ebranchformer encoder: invalid metadata values (must be > 0)";
        return out;
    }
    out.encoderChunkFrames = T;
    out.passed = true;
    return out;
}

OnlineGuardResult GuardLstmEncoder(
    const Ort::ModelMetadata& meta,
    OrtAllocator* alloc
) {
    OnlineGuardResult out;
    out.passed = false;

    int32_t numEncoderLayers, T, decodeChunkLen, rnnHiddenSize, dModel;
    if (!ReadRequiredMetadataInt32(meta, alloc, "num_encoder_layers", &numEncoderLayers, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "T", &T, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "decode_chunk_len", &decodeChunkLen, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "rnn_hidden_size", &rnnHiddenSize, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "d_model", &dModel, &out.error)) {
        return out;
    }
    if (numEncoderLayers <= 0 || T <= 0 || decodeChunkLen <= 0 || rnnHiddenSize <= 0 || dModel <= 0) {
        out.error = "lstm encoder: invalid metadata values (must be > 0)";
        return out;
    }
    out.encoderChunkFrames = T;
    out.passed = true;
    return out;
}

OnlineGuardResult GuardZipformerEncoder(
    const Ort::ModelMetadata& meta,
    OrtAllocator* alloc
) {
    OnlineGuardResult out;
    out.passed = false;

    std::vector<int32_t> encoderDims, attentionDims, numEncoderLayers, cnnModuleKernels, leftContextLen;
    int32_t T, decodeChunkLen;
    if (!ReadRequiredMetadataInt32Vec(meta, alloc, "encoder_dims", &encoderDims, &out.error) ||
        !ReadRequiredMetadataInt32Vec(meta, alloc, "attention_dims", &attentionDims, &out.error) ||
        !ReadRequiredMetadataInt32Vec(meta, alloc, "num_encoder_layers", &numEncoderLayers, &out.error) ||
        !ReadRequiredMetadataInt32Vec(meta, alloc, "cnn_module_kernels", &cnnModuleKernels, &out.error) ||
        !ReadRequiredMetadataInt32Vec(meta, alloc, "left_context_len", &leftContextLen, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "T", &T, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "decode_chunk_len", &decodeChunkLen, &out.error)) {
        return out;
    }
    if (encoderDims.empty() || numEncoderLayers.empty() || T <= 0 || decodeChunkLen <= 0) {
        out.error = "zipformer encoder: invalid metadata (empty vectors or non-positive scalars)";
        return out;
    }
    out.encoderChunkFrames = T;
    out.passed = true;
    return out;
}

OnlineGuardResult GuardZipformer2Encoder(
    const Ort::ModelMetadata& meta,
    OrtAllocator* alloc
) {
    OnlineGuardResult out;
    out.passed = false;

    std::vector<int32_t> encoderDims, queryHeadDims, valueHeadDims, numHeads,
                         numEncoderLayers, cnnModuleKernels, leftContextLen;
    int32_t T, decodeChunkLen;
    if (!ReadRequiredMetadataInt32Vec(meta, alloc, "encoder_dims", &encoderDims, &out.error) ||
        !ReadRequiredMetadataInt32Vec(meta, alloc, "query_head_dims", &queryHeadDims, &out.error) ||
        !ReadRequiredMetadataInt32Vec(meta, alloc, "value_head_dims", &valueHeadDims, &out.error) ||
        !ReadRequiredMetadataInt32Vec(meta, alloc, "num_heads", &numHeads, &out.error) ||
        !ReadRequiredMetadataInt32Vec(meta, alloc, "num_encoder_layers", &numEncoderLayers, &out.error) ||
        !ReadRequiredMetadataInt32Vec(meta, alloc, "cnn_module_kernels", &cnnModuleKernels, &out.error) ||
        !ReadRequiredMetadataInt32Vec(meta, alloc, "left_context_len", &leftContextLen, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "T", &T, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "decode_chunk_len", &decodeChunkLen, &out.error)) {
        return out;
    }
    if (encoderDims.empty() || numEncoderLayers.empty() || T <= 0 || decodeChunkLen <= 0) {
        out.error = "zipformer2 encoder: invalid metadata (empty vectors or non-positive scalars)";
        return out;
    }
    out.encoderChunkFrames = T;
    out.passed = true;
    return out;
}

// ── NeMo Transducer guard ──────────────────────────────────────────────

OnlineGuardResult GuardNemoTransducerEncoder(
    const Ort::ModelMetadata& meta,
    OrtAllocator* alloc
) {
    OnlineGuardResult out;
    out.passed = false;

    int32_t vocabSize, windowSize, chunkShift, subsamplingFactor,
            predRnnLayers, predHidden,
            cacheLastChannelDim1, cacheLastChannelDim2, cacheLastChannelDim3,
            cacheLastTimeDim1, cacheLastTimeDim2, cacheLastTimeDim3;

    if (!ReadRequiredMetadataInt32(meta, alloc, "vocab_size", &vocabSize, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "window_size", &windowSize, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "chunk_shift", &chunkShift, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "subsampling_factor", &subsamplingFactor, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "pred_rnn_layers", &predRnnLayers, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "pred_hidden", &predHidden, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "cache_last_channel_dim1", &cacheLastChannelDim1, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "cache_last_channel_dim2", &cacheLastChannelDim2, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "cache_last_channel_dim3", &cacheLastChannelDim3, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "cache_last_time_dim1", &cacheLastTimeDim1, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "cache_last_time_dim2", &cacheLastTimeDim2, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "cache_last_time_dim3", &cacheLastTimeDim3, &out.error)) {
        return out;
    }
    if (vocabSize <= 0 || windowSize <= 0 || chunkShift <= 0 || subsamplingFactor <= 0 ||
        predRnnLayers <= 0 || predHidden <= 0) {
        out.error = "NeMo transducer encoder: invalid metadata values (must be > 0)";
        return out;
    }
    // The NeMo recognizer decodes in chunks of window_size frames (ChunkSize()).
    out.encoderChunkFrames = windowSize;
    out.passed = true;
    return out;
}

// Zapformer (upstream online-zapformer-transducer-model.cc): the encoder reads `T` and
// `decode_chunk_len` with SHERPA_ONNX_READ_META_DATA (exit(-1) when missing); its states
// are derived from the session: input 0 is the features, inputs 1.. are the states, and
// the outputs mirror the inputs. A mismatch also ends in exit(-1) there. The same holds for
// a state without exactly one dynamic (batch) axis, a state that is neither float nor int64,
// an unparsable norm_init_stats/norm_init_len list, and a cached_norm_stats_<i> /
// cached_norm_len_<i> state whose list has no entry i. All of these are checked here.
// Returns i when name is prefix + "<digits>", else -1 (upstream LayerIndex). More than 9 digits
// return kZapformerLayerIndexTooLarge: upstream's std::stoi would throw out_of_range there.
constexpr int32_t kZapformerLayerIndexTooLarge = -2;
int32_t ZapformerLayerIndex(const std::string& name, const std::string& prefix) {
    if (name.compare(0, prefix.size(), prefix) != 0) return -1;
    const std::string rest = name.substr(prefix.size());
    if (rest.empty()) return -1;
    for (char c : rest) {
        if (c < '0' || c > '9') return -1;
    }
    if (rest.size() > 9) return kZapformerLayerIndexTooLarge;
    return std::stoi(rest);
}

// Mirrors upstream (SplitStringToFloats, omit_empty_strings): only an absent/empty value is an
// empty list; it is split at ',' and zero length entries are dropped, but every other entry,
// a whitespace-only one included, must be a float (else upstream exits).
bool ReadZapformerNormList(
    const Ort::ModelMetadata& meta,
    OrtAllocator* alloc,
    const char* key,
    std::vector<float>* out,
    std::string* error
) {
    out->clear();
    std::string text;
    if (!ReadOptionalMetadataString(meta, alloc, key, &text) || text.empty()) return true;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t comma = text.find(',', start);
        const std::string token =
            text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (!token.empty()) {
            float value = 0.f;
            if (!ParseFloatStrict(token, &value)) {
                out->clear();
                *error = std::string("zapformer encoder: invalid ") + key +
                         " (not a comma separated float list)";
                return false;
            }
            out->push_back(value);
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return true;
}

OnlineGuardResult GuardZapformerEncoder(
    const Ort::ModelMetadata& meta,
    OrtAllocator* alloc,
    const Ort::Session& encoderSession
) {
    OnlineGuardResult out;
    out.passed = false;

    int32_t T, decodeChunkLen;
    if (!ReadRequiredMetadataInt32(meta, alloc, "T", &T, &out.error) ||
        !ReadRequiredMetadataInt32(meta, alloc, "decode_chunk_len", &decodeChunkLen, &out.error)) {
        return out;
    }
    if (T <= 0 || decodeChunkLen <= 0) {
        out.error = "zapformer encoder: invalid metadata (T and decode_chunk_len must be > 0)";
        return out;
    }
    const size_t numInputs = encoderSession.GetInputCount();
    const size_t numOutputs = encoderSession.GetOutputCount();
    if (numInputs < 3 || numOutputs != numInputs) {
        out.error = "zapformer encoder: unexpected " + std::to_string(numInputs) + " inputs and " +
                    std::to_string(numOutputs) +
                    " outputs (need at least 3 inputs and as many outputs)";
        return out;
    }

    std::vector<float> normInitStats;
    std::vector<float> normInitLen;
    if (!ReadZapformerNormList(meta, alloc, "norm_init_stats", &normInitStats, &out.error) ||
        !ReadZapformerNormList(meta, alloc, "norm_init_len", &normInitLen, &out.error)) {
        return out;
    }

    for (size_t i = 1; i < numInputs; ++i) {
        Ort::AllocatedStringPtr namePtr = encoderSession.GetInputNameAllocated(i, alloc);
        const std::string name = namePtr ? namePtr.get() : "";
        Ort::TypeInfo typeInfo = encoderSession.GetInputTypeInfo(i);
        if (typeInfo.GetONNXType() != ONNX_TYPE_TENSOR) {
            out.error = "zapformer encoder: input " + name + " is not a tensor";
            return out;
        }
        auto info = typeInfo.GetTensorTypeAndShapeInfo();
        const std::vector<int64_t> shape = info.GetShape();
        size_t dynamicAxes = 0;
        for (int64_t d : shape) {
            if (d < 0) ++dynamicAxes;
        }
        if (dynamicAxes != 1) {
            out.error = "zapformer encoder: state " + name + " has " + std::to_string(dynamicAxes) +
                        " dynamic axes (need exactly one batch axis), shape " + ShapeToString(shape);
            return out;
        }
        const ONNXTensorElementDataType type = info.GetElementType();
        if (type != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT && type != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64) {
            out.error = "zapformer encoder: state " + name + " has unsupported element type " +
                        std::to_string(static_cast<int>(type)) + " (need float or int64)";
            return out;
        }
        const std::vector<float>* list = nullptr;
        const char* key = nullptr;
        int32_t idx = ZapformerLayerIndex(name, "cached_norm_stats_");
        if (idx == kZapformerLayerIndexTooLarge) {
            out.error = "zapformer encoder: state " + name + " has an index that is too large";
            return out;
        }
        if (idx >= 0) {
            list = &normInitStats;
            key = "norm_init_stats";
        } else {
            idx = ZapformerLayerIndex(name, "cached_norm_len_");
            if (idx == kZapformerLayerIndexTooLarge) {
                out.error = "zapformer encoder: state " + name + " has an index that is too large";
                return out;
            }
            if (idx >= 0) {
                list = &normInitLen;
                key = "norm_init_len";
            }
        }
        if (list && idx >= static_cast<int32_t>(list->size())) {
            out.error = std::string("zapformer encoder: metadata '") + key + "' has no entry for state " +
                        name + " (" + std::to_string(list->size()) +
                        " entries); re-export the model with the latest zapformer export script";
            return out;
        }
    }
    // Upstream zapformer ChunkSize() is T.
    out.encoderChunkFrames = T;
    out.passed = true;
    return out;
}

// ── Icefall Transducer dispatcher ──────────────────────────────────────

OnlineGuardResult GuardIcefallEncoder(
    const Ort::Session& session, const Ort::ModelMetadata& meta, OrtAllocator* alloc) {
    OnlineGuardResult out;
    out.passed = false;
    std::string modelType;
    if (!ReadRequiredMetadataString(meta, alloc, "model_type", &modelType, &out.error)) {
        return out;
    }
    if (modelType == "conformer") return GuardConformerEncoder(meta, alloc);
    if (modelType == "ebranchformer") return GuardEbranchformerEncoder(meta, alloc);
    if (modelType == "lstm") return GuardLstmEncoder(meta, alloc);
    if (modelType == "zipformer") return GuardZipformerEncoder(meta, alloc);
    if (modelType == "zipformer2") return GuardZipformer2Encoder(meta, alloc);
    if (modelType == "zapformer") return GuardZapformerEncoder(meta, alloc, session);
    out.error = "unknown transducer encoder model_type: '" + modelType + "'";
    return out;
}

// Offline transducer encoders expose feature and length tensors at both ends.
// A failed metadata check alone cannot identify that layout. Check only on failure,
// using the already opened encoder and decoder.
bool ConfirmsOfflineTransducer(
    const Ort::Session& encoder, const Ort::ModelMetadata& meta, OrtAllocator* alloc,
    const SttModelPaths& paths, Ort::Env& env, const Ort::SessionOptions& opts) {
    try {
        if (encoder.GetInputCount() != 2 || encoder.GetOutputCount() != 2 ||
            !LookupMetadataValue(meta, "decode_chunk_len", alloc).empty() ||
            !LookupMetadataValue(meta, "cache_last_channel_dim1", alloc).empty() ||
            !LookupMetadataValue(meta, "streaming_model_type", alloc).empty()) {
            return false;
        }
        const auto isLength = [](const Ort::TypeInfo& type) {
            if (type.GetONNXType() != ONNX_TYPE_TENSOR) return false;
            const auto tensor = type.GetTensorTypeAndShapeInfo();
            const auto element = tensor.GetElementType();
            return tensor.GetDimensionsCount() == 1 &&
                   (element == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32 ||
                    element == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64);
        };
        const auto isFeatures = [](const Ort::TypeInfo& type) {
            if (type.GetONNXType() != ONNX_TYPE_TENSOR) return false;
            const auto tensor = type.GetTensorTypeAndShapeInfo();
            return tensor.GetDimensionsCount() == 3 &&
                   tensor.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT;
        };
        if (!isFeatures(encoder.GetInputTypeInfo(0)) || !isLength(encoder.GetInputTypeInfo(1)) ||
            !isFeatures(encoder.GetOutputTypeInfo(0)) || !isLength(encoder.GetOutputTypeInfo(1)) ||
            !std::filesystem::is_regular_file(paths.tokens) || !std::ifstream(paths.tokens).good() ||
            !std::filesystem::is_regular_file(paths.joiner)) {
            return false;
        }
        // The decoder probe already opened its file. Verify the last graph before
        // classifying the pack, leaving the original diagnostic on a load failure.
        const auto joiner = CreateOrtSession(env, paths.joiner, opts);
        (void)joiner;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

OnlineGuardResult GuardIcefallTransducer(const SttModelPaths& paths, bool confirmOffline) {
    OnlineGuardResult out;
    out.passed = false;

    try {
        sherpa_onnx::NativeEnvReadLock environment;
        Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "stt_transducer_guard");
        Ort::SessionOptions opts;

        Ort::Session encoderSession = CreateOrtSession(env, paths.encoder, opts);
        Ort::ModelMetadata encoderMeta = encoderSession.GetModelMetadata();
        Ort::AllocatorWithDefaultOptions alloc;
        out = GuardIcefallEncoder(encoderSession, encoderMeta, alloc);
        if (!out.passed) {
            out.offlineOnly = confirmOffline &&
                ConfirmsOfflineTransducer(encoderSession, encoderMeta, alloc, paths, env, opts);
            return out;
        }

        // ── Decoder ────────────────────────────────────────────────
        Ort::Session decoderSession = CreateOrtSession(env, paths.decoder, opts);
        Ort::ModelMetadata decoderMeta = decoderSession.GetModelMetadata();

        int32_t vocabSize, contextSize;
        if (!ReadRequiredMetadataInt32(decoderMeta, alloc, "vocab_size", &vocabSize, &out.error) ||
            !ReadRequiredMetadataInt32(decoderMeta, alloc, "context_size", &contextSize, &out.error)) {
            out.passed = false;
            return out;
        }
        if (vocabSize <= 0 || contextSize <= 0) {
            out.passed = false;
            out.error = "transducer decoder: vocab_size/context_size must be > 0";
            return out;
        }

        // ── Joiner ─────────────────────────────────────────────────
        // Joiner has no required metadata; just verify it loads.
        Ort::Session joinerSession = CreateOrtSession(env, paths.joiner, opts);
        (void)joinerSession;

    } catch (const std::exception& e) {
        out.passed = false;
        out.error = std::string("transducer guard exception: ") + e.what();
        return out;
    }

    out.passed = true;
    return out;
}

}  // anonymous namespace

// ── Public entry point ─────────────────────────────────────────────────

OnlineGuardResult GuardTransducerOnlineCompatibility(
    const SttModelPaths& paths,
    bool confirmOffline
) {
    OnlineGuardResult out;
    out.passed = false;

    // Validate required files exist
    if (paths.encoder.empty()) {
        out.error = "transducer: encoder path is empty";
        return out;
    }
    if (paths.decoder.empty()) {
        out.error = "transducer: decoder path is empty";
        return out;
    }
    if (paths.joiner.empty()) {
        out.error = "transducer: joiner path is empty";
        return out;
    }
    if (!FileExists(paths.encoder)) {
        out.error = "transducer: encoder file not found: " + paths.encoder;
        return out;
    }
    if (!FileExists(paths.decoder)) {
        out.error = "transducer: decoder file not found: " + paths.decoder;
        return out;
    }
    if (!FileExists(paths.joiner)) {
        out.error = "transducer: joiner file not found: " + paths.joiner;
        return out;
    }

    // Decide between NeMo and Icefall by probing decoder output count.
    // NeMo decoder has >1 output (state outputs); Icefall decoders have exactly 1.
    try {
        sherpa_onnx::NativeEnvReadLock environment;
        Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "stt_transducer_probe");
        Ort::SessionOptions opts;
        Ort::Session decoderProbe = CreateOrtSession(env, paths.decoder, opts);
        size_t decoderOutputCount = decoderProbe.GetOutputCount();

        if (decoderOutputCount > 1) {
            // NeMo transducer — validate from encoder metadata
            Ort::Session encoderSession = CreateOrtSession(env, paths.encoder, opts);
            Ort::ModelMetadata encoderMeta = encoderSession.GetModelMetadata();
            Ort::AllocatorWithDefaultOptions alloc;
            auto guard = GuardNemoTransducerEncoder(encoderMeta, alloc);
            if (confirmOffline && !guard.passed) {
                guard.offlineOnly = ConfirmsOfflineTransducer(encoderSession, encoderMeta, alloc, paths, env, opts);
            }
            return guard;
        }
    } catch (const std::exception& e) {
        out.error = std::string("transducer probe exception: ") + e.what();
        return out;
    }

    // Icefall transducer
    return GuardIcefallTransducer(paths, confirmOffline);
}

OnlineGuardResult GuardZipformer2TransducerOnlineCompatibility(
    const SttModelPaths& paths,
    const std::string& /*modelDir*/
) {
    OnlineGuardResult out;
    out.passed = false;

    if (paths.encoder.empty()) {
        out.error = "zipformer2 transducer: encoder path is empty";
        return out;
    }
    if (paths.decoder.empty()) {
        out.error = "zipformer2 transducer: decoder path is empty";
        return out;
    }
    if (paths.joiner.empty()) {
        out.error = "zipformer2 transducer: joiner path is empty";
        return out;
    }
    if (!FileExists(paths.encoder)) {
        out.error = "zipformer2 transducer: encoder file not found: " + paths.encoder;
        return out;
    }
    if (!FileExists(paths.decoder)) {
        out.error = "zipformer2 transducer: decoder file not found: " + paths.decoder;
        return out;
    }
    if (!FileExists(paths.joiner)) {
        out.error = "zipformer2 transducer: joiner file not found: " + paths.joiner;
        return out;
    }

    try {
        sherpa_onnx::NativeEnvReadLock environment;
        Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "kws_zipformer2_probe");
        Ort::SessionOptions opts;
        Ort::Session decoderProbe = CreateOrtSession(env, paths.decoder, opts);
        if (decoderProbe.GetOutputCount() > 1) {
            out.error =
                "zipformer2 transducer: NeMo-style decoder (multiple outputs) is not supported for KWS";
            return out;
        }

        Ort::Session encoderSession = CreateOrtSession(env, paths.encoder, opts);
        Ort::ModelMetadata encoderMeta = encoderSession.GetModelMetadata();
        Ort::AllocatorWithDefaultOptions alloc;

        std::string modelType;
        if (!ReadRequiredMetadataString(
                encoderMeta, alloc, "model_type", &modelType, &out.error)) {
            return out;
        }
        if (modelType != "zipformer2") {
            out.error =
                "zipformer2 transducer: encoder model_type must be 'zipformer2', got '" +
                modelType + "'";
            return out;
        }

        out = GuardZipformer2Encoder(encoderMeta, alloc);
        if (!out.passed) {
            return out;
        }

        Ort::Session decoderSession = CreateOrtSession(env, paths.decoder, opts);
        Ort::ModelMetadata decoderMeta = decoderSession.GetModelMetadata();
        int32_t vocabSize = 0;
        int32_t contextSize = 0;
        if (!ReadRequiredMetadataInt32(
                decoderMeta, alloc, "vocab_size", &vocabSize, &out.error) ||
            !ReadRequiredMetadataInt32(
                decoderMeta, alloc, "context_size", &contextSize, &out.error)) {
            out.passed = false;
            return out;
        }
        if (vocabSize <= 0 || contextSize <= 0) {
            out.passed = false;
            out.error = "zipformer2 transducer decoder: vocab_size/context_size must be > 0";
            return out;
        }

        Ort::Session joinerSession = CreateOrtSession(env, paths.joiner, opts);
        (void)joinerSession;
    } catch (const std::exception& e) {
        out.passed = false;
        out.error = std::string("zipformer2 transducer guard exception: ") + e.what();
        return out;
    }

    out.passed = true;
    return out;
}

// ── Offline counterpart ────────────────────────────────────────────────

OnlineGuardResult GuardTransducerOfflineCompatibility(
    const SttModelPaths& paths,
    const std::string& /*modelDir*/
) {
    OnlineGuardResult out;
    out.passed = true;

    if (paths.encoder.empty() || !FileExists(paths.encoder)) {
        return out;
    }

    std::string reason;
    try {
        sherpa_onnx::NativeEnvReadLock environment;
        Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "stt_transducer_offline_guard");
        Ort::SessionOptions opts;
        Ort::Session encoderSession = CreateOrtSession(env, paths.encoder, opts);
        Ort::ModelMetadata meta = encoderSession.GetModelMetadata();
        Ort::AllocatorWithDefaultOptions alloc;

        if (!LookupMetadataValue(meta, "decode_chunk_len", alloc).empty()) {
            reason = "the encoder metadata has 'decode_chunk_len'";
        } else if (!LookupMetadataValue(meta, "cache_last_channel_dim1", alloc).empty()) {
            reason = "the encoder metadata has 'cache_last_channel_dim1'";
        } else {
            const size_t inputCount = encoderSession.GetInputCount();
            for (size_t i = 0; i < inputCount && reason.empty(); ++i) {
                auto name = encoderSession.GetInputNameAllocated(i, alloc);
                const std::string n = name ? name.get() : "";
                if (n.rfind("cache", 0) == 0) {
                    reason = "the encoder takes the cache input '" + n + "'";
                }
            }
        }
    } catch (const std::exception&) {
        return out;
    }

    if (!reason.empty()) {
        out.passed = false;
        out.error = std::move(reason);
    }
    return out;
}

#else  // !SHERPA_ONNX_STT_GUARD_HAS_ORT

OnlineGuardResult GuardTransducerOnlineCompatibility(
    const SttModelPaths& /*paths*/,
    bool /*confirmOffline*/
) {
    return OnlineGuardResult{true, ""};
}

OnlineGuardResult GuardZipformer2TransducerOnlineCompatibility(
    const SttModelPaths& /*paths*/,
    const std::string& /*modelDir*/
) {
    return OnlineGuardResult{true, ""};
}

OnlineGuardResult GuardTransducerOfflineCompatibility(
    const SttModelPaths& /*paths*/,
    const std::string& /*modelDir*/
) {
    return OnlineGuardResult{true, ""};
}

#endif  // SHERPA_ONNX_STT_GUARD_HAS_ORT

}  // namespace sherpaonnx::stt::online_guard
