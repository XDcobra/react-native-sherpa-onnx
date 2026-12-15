/**
 * sherpa-onnx-stt-model-options.h
 *
 * The per-model STT switches (`modelOptions.{whisper,senseVoice,canary,funasrNano,qwen3Asr,
 * cohereTranscribe}` of the public API) and their one parser. Both bridges hand over a typed
 * OptionMap per block (Android: HashMap<String, Any> of String / Double / Boolean; iOS: the
 * NSDictionary converted key by key), so a number keeps its binary value (a seed of 123456789
 * is not printed to text and parsed again) and both platforms read the same keys.
 *
 * - A block that is absent or empty (`{}`) is the same: no options (std::nullopt).
 * - Only the keys that are present are set; the engine applies the upstream defaults for the rest.
 * - A key of the wrong type, a value the bridge could not type (an array, a map), a number that is
 *   not finite or beyond the float range, or an integer option that is not a whole number inside
 *   the 32-bit range (1.5 is rejected, not rounded) is an error that names the block and the key.
 * - Keys the parser does not know are ignored.
 * - Text values are kept as they are (the Qwen3 hotword list is normalised by the engine).
 */

#ifndef SHERPA_ONNX_STT_MODEL_OPTIONS_H
#define SHERPA_ONNX_STT_MODEL_OPTIONS_H

#include "OptionMap.h"

#include <cstdint>
#include <optional>
#include <string>

namespace sherpaonnx {

/** Model-specific options: Whisper (matches JS `modelOptions.whisper` / Android). */
struct SttWhisperOptions {
    std::optional<std::string> language;
    std::optional<std::string> task;
    std::optional<int32_t> tail_paddings;
    std::optional<bool> enable_token_timestamps;
    std::optional<bool> enable_segment_timestamps;
};

/** Model-specific options: SenseVoice. */
struct SttSenseVoiceOptions {
    std::optional<std::string> language;
    std::optional<bool> use_itn;
};

/** Model-specific options: Canary. */
struct SttCanaryOptions {
    std::optional<std::string> src_lang;
    std::optional<std::string> tgt_lang;
    std::optional<bool> use_pnc;
};

/** Model-specific options: FunASR Nano. */
struct SttFunAsrNanoOptions {
    std::optional<std::string> system_prompt;
    std::optional<std::string> user_prompt;
    std::optional<int32_t> max_new_tokens;
    std::optional<float> temperature;
    std::optional<float> top_p;
    std::optional<int32_t> seed;
    std::optional<std::string> language;
    std::optional<bool> itn;
    std::optional<std::string> hotwords;
};

/** Model-specific options: Qwen3 ASR (sherpa-onnx OfflineQwen3ASRModelConfig). */
struct SttQwen3AsrOptions {
    std::optional<int32_t> max_total_len;
    std::optional<int32_t> max_new_tokens;
    std::optional<float> temperature;
    std::optional<float> top_p;
    std::optional<int32_t> seed;
    /** Comma-separated phrases; applied per stream via SetOption (not hotwords_file). Optional. */
    std::optional<std::string> hotwords;
};

/** Model-specific options: Cohere Transcribe (OfflineCohereTranscribeModelConfig). */
struct SttCohereTranscribeOptions {
    std::optional<std::string> language;
    std::optional<bool> use_punct;
    std::optional<bool> use_itn;
};

/** The option blocks as the bridge got them; an empty map is an absent block. */
struct SttModelOptionBlocks {
    OptionMap whisper;
    OptionMap senseVoice;
    OptionMap canary;
    OptionMap funasrNano;
    OptionMap qwen3Asr;
    OptionMap cohereTranscribe;
};

/** The blocks parsed; a block that is absent or empty stays std::nullopt. */
struct ParsedSttModelOptions {
    std::optional<SttWhisperOptions> whisper;
    std::optional<SttSenseVoiceOptions> senseVoice;
    std::optional<SttCanaryOptions> canary;
    std::optional<SttFunAsrNanoOptions> funasrNano;
    std::optional<SttQwen3AsrOptions> qwen3Asr;
    std::optional<SttCohereTranscribeOptions> cohereTranscribe;
};

/** Pointer form for the config builders: null when the block is absent. */
template <typename T>
inline const T* SttOptionsPtr(const std::optional<T>& block) {
    return block.has_value() ? &*block : nullptr;
}

/**
 * Parses every block. False with `error` set ("modelOptions.<block>: option '<key>' ...") on the
 * first malformed value; `out` is untouched then.
 */
bool ParseSttModelOptions(const SttModelOptionBlocks& blocks, ParsedSttModelOptions* out,
                          std::string* error);

/**
 * The Qwen3 hotword list as the stream option wants it: phrases separated by ',' (the full-width
 * comma U+FF0C and line breaks also separate), each trimmed of ASCII and common Unicode spaces
 * (U+00A0, U+2000..U+200A, U+202F, U+205F, U+3000), empty parts dropped. The one normaliser of
 * both platforms; the engine applies it, the bridges pass the text as given.
 */
std::string NormalizeQwen3HotwordsCsv(const std::string& text);

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_STT_MODEL_OPTIONS_H
