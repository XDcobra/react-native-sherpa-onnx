#include "sherpa-onnx-stt-model-options.h"

#include <functional>
#include <string>
#include <vector>

namespace sherpaonnx {

namespace {

/**
 * Runs `fill` over a block and turns the first error into "modelOptions.<block>: <error>".
 * An empty block is absent: `present` stays false and `fill` is not called.
 */
bool ParseBlock(const char* name, const OptionMap& map, std::string* error,
                const std::function<void(OptionReader&)>& fill, bool* present) {
    *present = false;
    if (map.empty()) return true;
    std::string bad;
    if (!RejectUnsupportedOptions(map, &bad)) {
        *error = std::string("modelOptions.") + name + ": " + bad;
        return false;
    }
    OptionReader r(map);
    fill(r);
    if (!r.ok()) {
        *error = std::string("modelOptions.") + name + ": " + r.error();
        return false;
    }
    *present = true;
    return true;
}

/** The Unicode spaces trimmed around a hotword (the UTF-8 sequence, its length in bytes). */
size_t UnicodeSpaceLength(const std::string& s, size_t pos) {
    static const char* const kSpaces[] = {
        "\xC2\xA0",      // U+00A0 no-break space
        "\xE1\x9A\x80",  // U+1680 ogham space mark
        "\xE2\x80\x80", "\xE2\x80\x81", "\xE2\x80\x82", "\xE2\x80\x83", "\xE2\x80\x84",
        "\xE2\x80\x85", "\xE2\x80\x86", "\xE2\x80\x87", "\xE2\x80\x88", "\xE2\x80\x89",
        "\xE2\x80\x8A",  // U+2000..U+200A
        "\xE2\x80\xAF",  // U+202F narrow no-break space
        "\xE2\x81\x9F",  // U+205F medium mathematical space
        "\xE3\x80\x80",  // U+3000 ideographic space
    };
    if (pos >= s.size()) return 0;
    const char c = s[pos];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f') return 1;
    for (const char* sp : kSpaces) {
        const size_t n = std::char_traits<char>::length(sp);
        if (s.compare(pos, n, sp) == 0) return n;
    }
    return 0;
}

}  // namespace

std::string NormalizeQwen3HotwordsCsv(const std::string& text) {
    // Separators: ',' and the full-width comma U+FF0C, and line breaks. Each part is trimmed of
    // ASCII and common Unicode spaces; empty parts are dropped.
    std::vector<std::string> parts;
    std::string current;
    auto flush = [&]() {
        size_t a = 0;
        while (a < current.size()) {
            const size_t n = UnicodeSpaceLength(current, a);
            if (n == 0) break;
            a += n;
        }
        size_t b = current.size();
        while (b > a) {
            // Step back over one trailing space sequence (up to 3 bytes).
            size_t step = 0;
            for (size_t len = 1; len <= 3 && len <= b - a; ++len) {
                if (UnicodeSpaceLength(current, b - len) == len) {
                    step = len;
                    break;
                }
            }
            if (step == 0) break;
            b -= step;
        }
        if (b > a) parts.push_back(current.substr(a, b - a));
        current.clear();
    };
    for (size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (c == ',' || c == '\n' || c == '\r') {
            flush();
            ++i;
        } else if (text.compare(i, 3, "\xEF\xBC\x8C") == 0) {
            flush();
            i += 3;
        } else {
            current += c;
            ++i;
        }
    }
    flush();
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += ',';
        out += parts[i];
    }
    return out;
}

bool ParseSttModelOptions(const SttModelOptionBlocks& blocks, ParsedSttModelOptions* out,
                          std::string* error) {
    ParsedSttModelOptions parsed;
    std::string err;
    bool present = false;

    SttWhisperOptions whisper;
    if (!ParseBlock("whisper", blocks.whisper, &err, [&](OptionReader& r) {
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
    if (!ParseBlock("senseVoice", blocks.senseVoice, &err, [&](OptionReader& r) {
            senseVoice.language = r.str("language");
            senseVoice.use_itn = r.boolean("enableItn");
        }, &present)) {
        if (error) *error = err;
        return false;
    }
    if (present) parsed.senseVoice = senseVoice;

    SttCanaryOptions canary;
    if (!ParseBlock("canary", blocks.canary, &err, [&](OptionReader& r) {
            canary.src_lang = r.str("srcLang");
            canary.tgt_lang = r.str("tgtLang");
            canary.use_pnc = r.boolean("enablePunctuation");
        }, &present)) {
        if (error) *error = err;
        return false;
    }
    if (present) parsed.canary = canary;

    SttFunAsrNanoOptions funasr;
    if (!ParseBlock("funasrNano", blocks.funasrNano, &err, [&](OptionReader& r) {
            funasr.system_prompt = r.str("systemPrompt");
            funasr.user_prompt = r.str("userPrompt");
            funasr.max_new_tokens = r.int32("maxNewTokens");
            funasr.temperature = r.float32("temperature");
            funasr.top_p = r.float32("topP");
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
    if (!ParseBlock("qwen3Asr", blocks.qwen3Asr, &err, [&](OptionReader& r) {
            qwen3.max_total_len = r.int32("maxTotalLen");
            qwen3.max_new_tokens = r.int32("maxNewTokens");
            qwen3.temperature = r.float32("temperature");
            qwen3.top_p = r.float32("topP");
            qwen3.seed = r.int32("seed");
            qwen3.hotwords = r.str("hotwords");
        }, &present)) {
        if (error) *error = err;
        return false;
    }
    if (present) parsed.qwen3Asr = qwen3;

    SttCohereTranscribeOptions cohere;
    if (!ParseBlock("cohereTranscribe", blocks.cohereTranscribe, &err, [&](OptionReader& r) {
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
