#include "SttModelOptions.h"

#include <cmath>
#include <functional>

namespace sherpaonnx {

namespace {

/** A float option: a finite number. */
std::optional<float> Float(OptionReader& r, const std::string& key, std::string* bad) {
    const std::optional<double> d = r.num(key);
    if (!d.has_value()) return std::nullopt;
    if (!std::isfinite(*d)) {
        if (bad->empty()) *bad = "option '" + key + "' must be a finite number";
        return std::nullopt;
    }
    return static_cast<float>(*d);
}

/**
 * Runs `fill` over a block and turns the first error into "modelOptions.<block>: <error>".
 * An empty block is absent: `present` stays false and `fill` is not called.
 */
bool ParseBlock(const char* name, const OptionMap& map, std::string* error,
                const std::function<void(OptionReader&, std::string*)>& fill, bool* present) {
    *present = false;
    if (map.empty()) return true;
    OptionReader r(map);
    std::string bad;
    fill(r, &bad);
    if (!r.ok() || !bad.empty()) {
        *error = std::string("modelOptions.") + name + ": " + (r.ok() ? bad : r.error());
        return false;
    }
    *present = true;
    return true;
}

}  // namespace

bool ParseSttModelOptions(const SttModelOptionBlocks& blocks, ParsedSttModelOptions* out,
                          std::string* error) {
    ParsedSttModelOptions parsed;
    std::string err;
    bool present = false;

    SttWhisperOptions whisper;
    if (!ParseBlock("whisper", blocks.whisper, &err, [&](OptionReader& r, std::string*) {
            whisper.language = r.str("language");
            whisper.task = r.str("task");
            whisper.tail_paddings = r.int32("tailPaddings");
            whisper.enable_token_timestamps = r.boolean("enableTokenTimestamps");
            whisper.enable_segment_timestamps = r.boolean("enableSegmentTimestamps");
        }, &present)) {
        if (error) *error = err;
        return false;
    }
    if (present) parsed.whisper = whisper;

    SttSenseVoiceOptions senseVoice;
    if (!ParseBlock("senseVoice", blocks.senseVoice, &err, [&](OptionReader& r, std::string*) {
            senseVoice.language = r.str("language");
            senseVoice.use_itn = r.boolean("enableItn");
        }, &present)) {
        if (error) *error = err;
        return false;
    }
    if (present) parsed.senseVoice = senseVoice;

    SttCanaryOptions canary;
    if (!ParseBlock("canary", blocks.canary, &err, [&](OptionReader& r, std::string*) {
            canary.src_lang = r.str("srcLang");
            canary.tgt_lang = r.str("tgtLang");
            canary.use_pnc = r.boolean("enablePunctuation");
        }, &present)) {
        if (error) *error = err;
        return false;
    }
    if (present) parsed.canary = canary;

    SttFunAsrNanoOptions funasr;
    if (!ParseBlock("funasrNano", blocks.funasrNano, &err, [&](OptionReader& r, std::string* bad) {
            funasr.system_prompt = r.str("systemPrompt");
            funasr.user_prompt = r.str("userPrompt");
            funasr.max_new_tokens = r.int32("maxNewTokens");
            funasr.temperature = Float(r, "temperature", bad);
            funasr.top_p = Float(r, "topP", bad);
            funasr.seed = r.int32("seed");
            funasr.language = r.str("language");
            funasr.itn = r.boolean("enableItn");
            funasr.hotwords = r.str("hotwords");
        }, &present)) {
        if (error) *error = err;
        return false;
    }
    if (present) parsed.funasrNano = funasr;

    SttQwen3AsrOptions qwen3;
    if (!ParseBlock("qwen3Asr", blocks.qwen3Asr, &err, [&](OptionReader& r, std::string* bad) {
            qwen3.max_total_len = r.int32("maxTotalLen");
            qwen3.max_new_tokens = r.int32("maxNewTokens");
            qwen3.temperature = Float(r, "temperature", bad);
            qwen3.top_p = Float(r, "topP", bad);
            qwen3.seed = r.int32("seed");
            qwen3.hotwords = r.str("hotwords");
        }, &present)) {
        if (error) *error = err;
        return false;
    }
    if (present) parsed.qwen3Asr = qwen3;

    SttCohereTranscribeOptions cohere;
    if (!ParseBlock("cohereTranscribe", blocks.cohereTranscribe, &err, [&](OptionReader& r, std::string*) {
            cohere.language = r.str("language");
            cohere.use_punct = r.boolean("enablePunctuation");
            cohere.use_itn = r.boolean("enableItn");
        }, &present)) {
        if (error) *error = err;
        return false;
    }
    if (present) parsed.cohereTranscribe = cohere;

    *out = std::move(parsed);
    return true;
}

}  // namespace sherpaonnx
