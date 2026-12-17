/**
 * sherpa-onnx-stt-online-guard.h
 *
 * Public interface for the STT online-compatibility guard. Validates that a
 * detected STT model can safely be used with the OnlineRecognizer (streaming)
 * path in sherpa-onnx without triggering SHERPA_ONNX_EXIT(-1).
 *
 * Architecture mirrors the enhancement guard but covers 5+ model families:
 *   - Transducer (Icefall + NeMo)
 *   - Paraformer (online)
 *   - CTC variants (Zipformer2, WeNet, NeMo, T-One)
 */
#ifndef SHERPA_ONNX_STT_ONLINE_GUARD_H
#define SHERPA_ONNX_STT_ONLINE_GUARD_H

#include "sherpa-onnx-model-detect.h"

#include <cstdint>
#include <string>

namespace sherpaonnx::stt::online_guard {

struct OnlineGuardResult {
    bool passed = true;
    std::string error;
    /**
     * Encoder chunk size (frames) from the encoder metadata of a transducer
     * (T for Icefall, window_size for NeMo); 0 when the family has none. Streaming STT sizes its tail padding with it.
     */
    int32_t encoderChunkFrames = 0;
    /** A failed transducer probe confirmed an offline encoder layout in a readable pack. */
    bool offlineOnly = false;
};

/**
 * Returns true if the given SttModelKind is a candidate for online/streaming
 * use (i.e. sherpa-onnx has an OnlineRecognizer path for it).
 */
bool IsStreamingCandidate(SttModelKind kind);

/**
 * Run safe, non-fatal online-compatibility guard for the given STT model.
 *
 * @param kind       Detected model kind (must be a streaming candidate).
 * @param paths      Resolved model paths (encoder, decoder, joiner, ctcModel, etc.).
 * @param modelDir   Root model directory (for path resolution context).
 * @return           Guard result: passed=true if model is online-compatible,
 *                   passed=false with error string if not.
 *
 * When ORT is not available at compile time, returns {passed=true} (optimistic fallback).
 */
OnlineGuardResult RunOnlineCompatibilityGuard(
    SttModelKind kind,
    const SttModelPaths& paths,
    const std::string& modelDir
);

// Per-family guards — internal, called by RunOnlineCompatibilityGuard.
// Exposed in header for unit testing.

// Only native initialization needs to distinguish a confirmed offline pack from other failures.
OnlineGuardResult GuardTransducerOnlineCompatibility(
    const SttModelPaths& paths,
    bool confirmOffline
);

/**
 * Like GuardTransducerOnlineCompatibility, but only accepts Icefall
 * encoder metadata model_type == "zipformer2". Rejects NeMo and other
 * Icefall transducer families (conformer / ebranchformer / lstm / zipformer v1).
 * Used by KWS detect (online KeywordSpotter packs).
 */
OnlineGuardResult GuardZipformer2TransducerOnlineCompatibility(
    const SttModelPaths& paths,
    const std::string& modelDir
);

/**
 * Offline counterpart: rejects a streaming transducer before it reaches the
 * OfflineRecognizer. Upstream validates the encoder tensor types there and
 * calls exit(-1) on a streaming encoder. The encoder is streaming when its
 * metadata carries `decode_chunk_len` (icefall families) or
 * `cache_last_channel_dim1` (NeMo), or when it takes cache inputs.
 *
 * passed=false carries the streaming signature in `error`. Unreadable
 * files pass (the recognizer reports those without exiting). Without ORT at
 * compile time the guard passes.
 */
OnlineGuardResult GuardTransducerOfflineCompatibility(
    const SttModelPaths& paths,
    const std::string& modelDir
);

OnlineGuardResult GuardParaformerOnlineCompatibility(
    const SttModelPaths& paths,
    const std::string& modelDir
);

OnlineGuardResult GuardCtcOnlineCompatibility(
    SttModelKind kind,
    const SttModelPaths& paths,
    const std::string& modelDir
);

}  // namespace sherpaonnx::stt::online_guard

#endif  // SHERPA_ONNX_STT_ONLINE_GUARD_H
