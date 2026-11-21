#!/usr/bin/env node
/**
 * Generate C++ embed data and TypeScript picker exports from catalog/model-language-catalog.json.
 *
 * Usage:
 *   node scripts/generate-model-language-catalog.mjs
 *   yarn generate:model-language-catalog
 */
import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const require = createRequire(import.meta.url);
const {
  readSources,
  alignmentPackStem,
} = require('./alignment-models/build_and_upload.js');
const {
  readSources: readOcrSources,
  ocrPackStem,
} = require('./ocr-models/build_and_upload.js');

const ROOT = path.join(__dirname, '..');
const CATALOG_PATH = path.join(ROOT, 'catalog/model-language-catalog.json');
const ALIGNMENT_SOURCES_CSV = path.join(
  ROOT,
  'scripts/alignment-models/sources.csv'
);
const OCR_SOURCES_CSV = path.join(ROOT, 'scripts/ocr-models/sources.csv');
const CPP_OUT = path.join(
  ROOT,
  'android/src/main/cpp/jni/model_detect/common/model_language_catalog.inc.h'
);
const TS_OUT = path.join(ROOT, 'src/model-languages/generated/catalog.ts');

const FUNASR_LABEL_TO_ISO = {
  中文: 'zh',
  英文: 'en',
  日文: 'ja',
  粤语: 'yue',
  韩文: 'ko',
  越南语: 'vi',
  印尼语: 'id',
  泰语: 'th',
  马来语: 'ms',
  菲律宾语: 'fil',
  阿拉伯语: 'ar',
  印地语: 'hi',
  保加利亚语: 'bg',
  克罗地亚语: 'hr',
  捷克语: 'cs',
  丹麦语: 'da',
  荷兰语: 'nl',
  爱沙尼亚语: 'et',
  芬兰语: 'fi',
  希腊语: 'el',
  匈牙利语: 'hu',
  爱尔兰语: 'ga',
  拉脱维亚语: 'lv',
  立陶宛语: 'lt',
  马耳他语: 'mt',
  波兰语: 'pl',
  葡萄牙语: 'pt',
  罗马尼亚语: 'ro',
  斯洛伐克语: 'sk',
  斯洛文尼亚语: 'sl',
  瑞典语: 'sv',
};

const TAG_ALIASES = { jw: 'jv' };
const PRIMARY_TAGS_THREE_LETTER = new Set(['yue', 'haw', 'fil', 'nan']);

function pushUnique(out, code) {
  if (code && !out.includes(code)) {
    out.push(code);
  }
}

function normalizePublicLanguageTag(raw) {
  const trimmed = raw.trim();
  const t = trimmed.toLowerCase();
  if (!t || t === 'auto') return undefined;
  const aliased = TAG_ALIASES[t] ?? t;
  if (aliased.length === 2 && /^[a-z]{2}$/.test(aliased)) return aliased;
  if (aliased === 'nan') return 'nan';
  if (aliased.length === 3 && /^[a-z]{3}$/.test(aliased)) {
    if (PRIMARY_TAGS_THREE_LETTER.has(aliased)) return aliased;
  }
  if (
    aliased.length === 5 &&
    aliased[2] === '-' &&
    /^[a-z]{2}$/.test(aliased.slice(0, 2)) &&
    /^[A-Z]{2}$/.test(aliased.slice(3, 5))
  ) {
    return aliased.slice(0, 2);
  }
  const fun = FUNASR_LABEL_TO_ISO[trimmed];
  if (fun != null) return fun;
  return undefined;
}

function dolphinLocaleIdToPublicLanguageHint(id) {
  const t = id.trim().toLowerCase();
  if (!t) return undefined;
  if (t === 'jw-id') return 'jv';
  if (t.startsWith('zh-')) return 'zh';
  if (t.startsWith('ct-')) return 'yue';
  if (t.startsWith('ja-')) return 'ja';
  if (t.startsWith('ko-')) return 'ko';
  if (t.startsWith('en-')) return 'en';
  const first = t.split('-')[0] ?? '';
  if (first.length === 2 && /^[a-z]{2}$/.test(first)) {
    return TAG_ALIASES[first] ?? first;
  }
  return undefined;
}

function rowFromEntry(entry) {
  const fromFun = FUNASR_LABEL_TO_ISO[entry.id];
  if (fromFun) {
    return { iso6391Hint: fromFun, id: entry.id };
  }
  const n = normalizePublicLanguageTag(entry.id);
  if (n) {
    return { iso6391Hint: n, id: entry.id };
  }
  const dolphin = dolphinLocaleIdToPublicLanguageHint(entry.id);
  if (dolphin) {
    return { iso6391Hint: dolphin, id: entry.id };
  }
  return null;
}

function rowsFromSttSpec(spec) {
  if (spec.hints) {
    return spec.hints.map((h) => ({ iso6391Hint: h, id: h }));
  }
  if (spec.entries) {
    const exclude = new Set(spec.excludeFromHints ?? []);
    const rows = [];
    for (const e of spec.entries) {
      if (exclude.has(e.id)) continue;
      const row = rowFromEntry(e);
      if (row) rows.push(row);
    }
    return rows;
  }
  return [];
}

function rowsFromTtsHints(hints) {
  return hints.map((h) => ({ iso6391Hint: h, id: h }));
}

function hintsFromRows(rows) {
  const out = [];
  for (const row of rows) {
    pushUnique(out, row.iso6391Hint);
  }
  return out;
}

function hintsFromEntries(entries, excludeIds = []) {
  return hintsFromRows(rowsFromSttSpec({ entries, excludeFromHints: excludeIds }));
}

function cppString(s) {
  return JSON.stringify(s);
}

function cppStringArray(values) {
  const items = values.map((v) => cppString(v)).join(', ');
  return `{${items}}`;
}

function cppPublicLanguageRow(row) {
  return `PublicLanguageRow{${cppString(row.iso6391Hint)}, ${cppString(row.id)}}`;
}

function cppRowArray(rows) {
  const items = rows.map((r) => cppPublicLanguageRow(r)).join(', ');
  return `{${items}}`;
}

function validateCatalog(catalog) {
  if (catalog.version !== 1) {
    throw new Error(`Unsupported catalog version: ${catalog.version}`);
  }
  if (
    !catalog.tts ||
    !catalog.stt ||
    !catalog.alignment ||
    !catalog.ocr ||
    !catalog.speakerEmbedding ||
    !catalog.diarization
  ) {
    throw new Error(
      'Catalog must have tts, stt, alignment, ocr, speakerEmbedding, and diarization domains'
    );
  }
  if (
    !Array.isArray(catalog.speakerEmbedding.entries) ||
    catalog.speakerEmbedding.entries.length === 0
  ) {
    throw new Error('speakerEmbedding.entries must be a non-empty array');
  }
  for (const entry of catalog.speakerEmbedding.entries) {
    if (typeof entry?.id !== 'string' || !entry.id.trim()) {
      throw new Error('speakerEmbedding.entries require a non-empty id');
    }
    if (!Array.isArray(entry.hints) || entry.hints.length === 0) {
      throw new Error(
        `speakerEmbedding entry ${JSON.stringify(entry.id)} requires non-empty hints`
      );
    }
  }
  // Pack-id curated hints only (same pattern as speakerEmbedding). Diarization
  // packs are language-agnostic in the Library UI (pyannote, reverb, Sortformer
  // 4spk, Nemotron-3): omit entries so detect keeps empty derivedLanguages.
  // Sortformer/Nemotron remain usable on non-English audio even when English is
  // stronger; do not chip EN-only.
  if (!Array.isArray(catalog.diarization.entries)) {
    throw new Error('diarization.entries must be an array');
  }
  for (const entry of catalog.diarization.entries) {
    if (typeof entry?.id !== 'string' || !entry.id.trim()) {
      throw new Error('diarization.entries require a non-empty id');
    }
    if (!Array.isArray(entry.hints) || entry.hints.length === 0) {
      throw new Error(
        `diarization entry ${JSON.stringify(entry.id)} requires non-empty hints`
      );
    }
  }
  if (!catalog.alignment.wav2vec2?.hints?.length) {
    throw new Error('alignment.wav2vec2.hints must be a non-empty array');
  }
  if (!catalog.ocr.ppocr?.hints?.length) {
    throw new Error('ocr.ppocr.hints must be a non-empty array');
  }
  if (!catalog.ocr.ppocr?.entries?.length) {
    throw new Error('ocr.ppocr.entries must be a non-empty array');
  }
  if (!catalog.ocr.doctr?.hints?.length) {
    throw new Error('ocr.doctr.hints must be a non-empty array');
  }
  if (!catalog.ocr.doctr?.entries?.length) {
    throw new Error('ocr.doctr.entries must be a non-empty array');
  }
  if (!catalog.ocr.doc_vlm?.hints?.length) {
    throw new Error('ocr.doc_vlm.hints must be a non-empty array');
  }
  if (!catalog.ocr.nemotron_parse?.hints?.length) {
    throw new Error('ocr.nemotron_parse.hints must be a non-empty array');
  }
  if (!catalog.ocr.paddleocr_vl?.hints?.length) {
    throw new Error('ocr.paddleocr_vl.hints must be a non-empty array');
  }
  const funasr = catalog.stt.funasr_nano;
  if (funasr?.entries) {
    validateFunasrPickerVariants(funasr);
  }
  validateSttPacks(catalog.sttPacks);
}

/**
 * STT pack rows matched by name: packs of one model type can cover different
 * languages (Parakeet v2 English, v3 25 languages), and many types have no
 * type-wide rows. Each entry needs lowercase name substrings, normalized hints
 * and the source the languages come from.
 */
function validateSttPacks(sttPacks) {
  if (sttPacks == null) return;
  if (!Array.isArray(sttPacks.entries)) {
    throw new Error('sttPacks.entries must be an array');
  }
  for (const entry of sttPacks.entries) {
    const label = JSON.stringify(entry?.modelKeyMatch);
    if (
      !Array.isArray(entry?.modelKeyMatch) ||
      entry.modelKeyMatch.length === 0 ||
      entry.modelKeyMatch.some(
        (m) => typeof m !== 'string' || !m || m !== m.toLowerCase()
      )
    ) {
      throw new Error(
        `sttPacks entry ${label} needs non-empty lowercase modelKeyMatch strings`
      );
    }
    if (!Array.isArray(entry.hints) || entry.hints.length === 0) {
      throw new Error(`sttPacks entry ${label} requires non-empty hints`);
    }
    const seen = new Set();
    for (const hint of entry.hints) {
      if (normalizePublicLanguageTag(hint) !== hint || seen.has(hint)) {
        throw new Error(
          `sttPacks entry ${label} has an invalid or duplicate hint ${JSON.stringify(hint)}`
        );
      }
      seen.add(hint);
    }
    if (typeof entry.source !== 'string' || !entry.source.trim()) {
      throw new Error(`sttPacks entry ${label} requires a source`);
    }
  }
}

function validateFunasrPickerVariants(spec) {
  const variants = spec.pickerVariants;
  if (!variants?.nano?.length || !variants?.mlt?.length) {
    throw new Error('funasr_nano requires pickerVariants.nano and pickerVariants.mlt');
  }
  const entryIds = new Set(spec.entries.map((e) => e.id));
  for (const key of ['nano', 'mlt']) {
    for (const row of variants[key]) {
      if (!entryIds.has(row.id)) {
        throw new Error(
          `funasr_nano pickerVariants.${key} id ${JSON.stringify(row.id)} not in entries`
        );
      }
    }
  }
}

function sttConstName(modelType) {
  const map = {
    whisper: 'WHISPER_LANGUAGES',
    sense_voice: 'SENSEVOICE_LANGUAGES',
    canary: 'CANARY_LANGUAGES',
    funasr_nano: 'FUNASR_NANO_LANGUAGES',
    qwen3_asr: 'QWEN3_ASR_LANGUAGES',
    cohere_transcribe: 'COHERE_TRANSCRIBE_LANGUAGES',
    dolphin: 'DOLPHIN_INFO_LANGUAGES',
  };
  return map[modelType];
}

function sttGetterName(modelType) {
  const map = {
    whisper: 'getWhisperLanguages',
    sense_voice: 'getSenseVoiceLanguages',
    canary: 'getCanaryLanguages',
    funasr_nano: 'getFunasrNanoLanguages',
    qwen3_asr: 'getQwen3AsrLanguages',
    cohere_transcribe: 'getCohereTranscribeLanguages',
    dolphin: 'getDolphinInfoLanguages',
  };
  return map[modelType];
}

function emitCpp(catalog, sttRowsByType, ocrPackLangs) {
  const lines = [];
  lines.push('// GENERATED by scripts/generate-model-language-catalog.mjs — do not edit.');
  lines.push('#pragma once');
  lines.push('');
  lines.push('#include "sherpa-onnx-model-detect.h"');
  lines.push('');
  lines.push('#include <cctype>');
  lines.push('#include <string>');
  lines.push('#include <unordered_map>');
  lines.push('#include <vector>');
  lines.push('');
  lines.push('namespace sherpaonnx::model_language_catalog {');
  lines.push('');
  lines.push('inline bool IsSupertonic3ModelKey(const std::string& modelKey) {');
  lines.push('    if (modelKey.empty()) return false;');
  lines.push('    std::string lower;');
  lines.push('    lower.reserve(modelKey.size());');
  lines.push('    for (unsigned char c : modelKey) {');
  lines.push('        lower.push_back(static_cast<char>(std::tolower(c)));');
  lines.push('    }');
  lines.push('    if (lower.find("supertonic") == std::string::npos) return false;');
  lines.push('    if (lower.find("supertonic-3") != std::string::npos) return true;');
  lines.push('    if (lower.find("supertonic_3") != std::string::npos) return true;');
  lines.push('    if (lower.find("supertonic-v3") != std::string::npos) return true;');
  lines.push('    const std::string needle = "supertonic3";');
  lines.push('    const auto pos = lower.find(needle);');
  lines.push('    if (pos == std::string::npos) return false;');
  lines.push('    const std::size_t after = pos + needle.size();');
  lines.push('    if (after >= lower.size()) return true;');
  lines.push('    const char next = lower[after];');
  lines.push('    return next == \'_\' || next == \'-\' || next == \'.\';');
  lines.push('}');
  lines.push('');

  // TTS simple rows
  lines.push('inline const std::vector<PublicLanguageRow>& TtsSimpleRows(');
  lines.push('    const std::string& modelType) {');
  lines.push(
    '    static const std::unordered_map<std::string, std::vector<PublicLanguageRow>> kMap = {'
  );
  for (const [modelType, spec] of Object.entries(catalog.tts)) {
    if (spec.hints) {
      lines.push(
        `        {${cppString(modelType)}, ${cppRowArray(rowsFromTtsHints(spec.hints))}},`
      );
    }
  }
  lines.push('    };');
  lines.push('    static const std::vector<PublicLanguageRow> kEmpty;');
  lines.push('    const auto it = kMap.find(modelType);');
  lines.push('    return it == kMap.end() ? kEmpty : it->second;');
  lines.push('}');
  lines.push('');

  // Supertonic variants
  const supertonic = catalog.tts.supertonic;
  if (supertonic?.variants) {
    for (const v of supertonic.variants) {
      if (v.modelKeyMatch === 'default') {
        lines.push('inline const std::vector<PublicLanguageRow>& SupertonicDefaultRows() {');
        lines.push(
          `    static const std::vector<PublicLanguageRow> kRows = ${cppRowArray(rowsFromTtsHints(v.hints))};`
        );
        lines.push('    return kRows;');
        lines.push('}');
      } else {
        lines.push('inline const std::vector<PublicLanguageRow>& SupertonicV3Rows() {');
        lines.push(
          `    static const std::vector<PublicLanguageRow> kRows = ${cppRowArray(rowsFromTtsHints(v.hints))};`
        );
        lines.push('    return kRows;');
        lines.push('}');
      }
    }
    lines.push('');
    lines.push('inline const std::vector<PublicLanguageRow>& TtsSupertonicRows(');
    lines.push('    const std::string& modelKey) {');
    lines.push('    if (IsSupertonic3ModelKey(modelKey)) {');
    lines.push('        return SupertonicV3Rows();');
    lines.push('    }');
    lines.push('    return SupertonicDefaultRows();');
    lines.push('}');
    lines.push('');
  }

  // STT rows
  lines.push('inline const std::vector<PublicLanguageRow>& SttRowsForModelType(');
  lines.push('    const std::string& modelType) {');
  lines.push(
    '    static const std::unordered_map<std::string, std::vector<PublicLanguageRow>> kMap = {'
  );
  for (const [modelType, rows] of Object.entries(sttRowsByType)) {
    lines.push(`        {${cppString(modelType)}, ${cppRowArray(rows)}},`);
  }
  lines.push('    };');
  lines.push('    static const std::vector<PublicLanguageRow> kEmpty;');
  lines.push('    const auto it = kMap.find(modelType);');
  lines.push('    return it == kMap.end() ? kEmpty : it->second;');
  lines.push('}');
  lines.push('');

  // STT pack rows (name substring match, first entry wins)
  const sttPackEntries = catalog.sttPacks?.entries ?? [];
  lines.push('inline const std::vector<PublicLanguageRow>& SttPackRowsForModelKey(');
  lines.push('    const std::string& modelKey) {');
  lines.push('    struct Entry {');
  lines.push('        std::vector<std::string> matches;');
  lines.push('        std::vector<PublicLanguageRow> rows;');
  lines.push('    };');
  lines.push('    static const std::vector<Entry> kEntries = {');
  for (const entry of sttPackEntries) {
    lines.push(
      `        {${cppStringArray(entry.modelKeyMatch)}, ${cppRowArray(rowsFromTtsHints(entry.hints))}},`
    );
  }
  lines.push('    };');
  lines.push('    static const std::vector<PublicLanguageRow> kEmpty;');
  lines.push('    if (modelKey.empty()) return kEmpty;');
  lines.push('    std::string lower = modelKey;');
  lines.push('    for (char& c : lower) {');
  lines.push('        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));');
  lines.push('    }');
  lines.push('    for (const auto& entry : kEntries) {');
  lines.push('        for (const auto& match : entry.matches) {');
  lines.push('            if (lower.find(match) != std::string::npos) return entry.rows;');
  lines.push('        }');
  lines.push('    }');
  lines.push('    return kEmpty;');
  lines.push('}');
  lines.push('');

  // Alignment rows
  lines.push('inline const std::vector<PublicLanguageRow>& AlignmentRowsForModelType(');
  lines.push('    const std::string& modelType) {');
  lines.push(
    '    static const std::unordered_map<std::string, std::vector<PublicLanguageRow>> kMap = {'
  );
  for (const [modelType, spec] of Object.entries(catalog.alignment)) {
    if (spec.hints) {
      lines.push(
        `        {${cppString(modelType)}, ${cppRowArray(rowsFromTtsHints(spec.hints))}},`
      );
    }
  }
  lines.push('    };');
  lines.push('    static const std::vector<PublicLanguageRow> kEmpty;');
  lines.push('    const auto it = kMap.find(modelType);');
  lines.push('    return it == kMap.end() ? kEmpty : it->second;');
  lines.push('}');
  lines.push('');

  // OCR family rows
  lines.push('inline const std::vector<PublicLanguageRow>& OcrRowsForModelType(');
  lines.push('    const std::string& modelType) {');
  lines.push(
    '    static const std::unordered_map<std::string, std::vector<PublicLanguageRow>> kMap = {'
  );
  for (const [modelType, spec] of Object.entries(catalog.ocr)) {
    if (spec.hints) {
      lines.push(
        `        {${cppString(modelType)}, ${cppRowArray(rowsFromTtsHints(spec.hints))}},`
      );
    }
  }
  lines.push('    };');
  lines.push('    static const std::vector<PublicLanguageRow> kEmpty;');
  lines.push('    const auto it = kMap.find(modelType);');
  lines.push('    return it == kMap.end() ? kEmpty : it->second;');
  lines.push('}');
  lines.push('');

  // OCR pack-specific rows (from sources.csv)
  lines.push('inline std::string OcrPackLanguageStem(const std::string& modelKey) {');
  lines.push('    std::string stem = modelKey;');
  lines.push('    for (char& c : stem) {');
  lines.push('        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));');
  lines.push('    }');
  lines.push('    const std::string suffixes[] = {".tar.bz2", ".tar.gz", ".tar.zst"};');
  lines.push('    for (const auto& suf : suffixes) {');
  lines.push('        if (stem.size() >= suf.size() &&');
  lines.push('            stem.compare(stem.size() - suf.size(), suf.size(), suf) == 0) {');
  lines.push('            stem.resize(stem.size() - suf.size());');
  lines.push('            break;');
  lines.push('        }');
  lines.push('    }');
  lines.push('    static const char* kQuant[] = {');
  lines.push('        "-int8", "-fp16", "-fp32", "-q4f16", "-q8", "-q4", "-uint8", "-bnb4", "-quantized"};');
  lines.push('    for (const char* q : kQuant) {');
  lines.push('        const std::size_t qlen = std::char_traits<char>::length(q);');
  lines.push('        if (stem.size() >= qlen &&');
  lines.push('            stem.compare(stem.size() - qlen, qlen, q) == 0) {');
  lines.push('            stem.resize(stem.size() - qlen);');
  lines.push('            break;');
  lines.push('        }');
  lines.push('    }');
  lines.push('    return stem;');
  lines.push('}');
  lines.push('');
  lines.push('inline const std::vector<PublicLanguageRow>& OcrPackRowsForModelKey(');
  lines.push('    const std::string& modelKey) {');
  lines.push('    static const std::unordered_map<std::string, std::vector<PublicLanguageRow>> kById = {');
  for (const [id, langs] of Object.entries(ocrPackLangs.byId)) {
    if (langs.length === 0) continue;
    lines.push(
      `        {${cppString(id)}, ${cppRowArray(rowsFromTtsHints(langs))}},`
    );
  }
  lines.push('    };');
  lines.push('    static const std::unordered_map<std::string, std::vector<PublicLanguageRow>> kByStem = {');
  for (const [stem, langs] of Object.entries(ocrPackLangs.byStem)) {
    if (langs.length === 0) continue;
    lines.push(
      `        {${cppString(stem)}, ${cppRowArray(rowsFromTtsHints(langs))}},`
    );
  }
  lines.push('    };');
  lines.push('    static const std::vector<PublicLanguageRow> kEmpty;');
  lines.push('    if (modelKey.empty()) return kEmpty;');
  lines.push('    std::string lower = modelKey;');
  lines.push('    for (char& c : lower) {');
  lines.push('        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));');
  lines.push('    }');
  lines.push('    const auto byId = kById.find(lower);');
  lines.push('    if (byId != kById.end()) return byId->second;');
  lines.push('    const auto byStem = kByStem.find(OcrPackLanguageStem(lower));');
  lines.push('    if (byStem != kByStem.end()) return byStem->second;');
  lines.push('    return kEmpty;');
  lines.push('}');
  lines.push('');

  // Speaker-embedding pack rows (curated per asset id)
  const speakerEntries = catalog.speakerEmbedding?.entries ?? [];
  lines.push('inline std::string SpeakerEmbeddingPackLanguageStem(const std::string& modelKey) {');
  lines.push('    std::string stem = modelKey;');
  lines.push('    for (char& c : stem) {');
  lines.push('        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));');
  lines.push('    }');
  lines.push('    const std::string suffixes[] = {".onnx", ".tar.bz2", ".tar.gz", ".tar.zst"};');
  lines.push('    for (const auto& suf : suffixes) {');
  lines.push('        if (stem.size() >= suf.size() &&');
  lines.push('            stem.compare(stem.size() - suf.size(), suf.size(), suf) == 0) {');
  lines.push('            stem.resize(stem.size() - suf.size());');
  lines.push('            break;');
  lines.push('        }');
  lines.push('    }');
  lines.push('    return stem;');
  lines.push('}');
  lines.push('');
  lines.push('inline const std::vector<PublicLanguageRow>& SpeakerEmbeddingPackRowsForModelKey(');
  lines.push('    const std::string& modelKey) {');
  lines.push('    static const std::unordered_map<std::string, std::vector<PublicLanguageRow>> kById = {');
  for (const entry of speakerEntries) {
    const id = String(entry.id).toLowerCase();
    lines.push(
      `        {${cppString(id)}, ${cppRowArray(rowsFromTtsHints(entry.hints))}},`
    );
  }
  lines.push('    };');
  lines.push('    static const std::vector<PublicLanguageRow> kEmpty;');
  lines.push('    if (modelKey.empty()) return kEmpty;');
  lines.push('    const std::string stem = SpeakerEmbeddingPackLanguageStem(modelKey);');
  lines.push('    const auto byId = kById.find(stem);');
  lines.push('    if (byId != kById.end()) return byId->second;');
  lines.push('    const auto byRaw = kById.find(modelKey);');
  lines.push('    if (byRaw != kById.end()) return byRaw->second;');
  lines.push('    return kEmpty;');
  lines.push('}');
  lines.push('');

  // Diarization pack rows (curated per asset id — same shape as speaker embedding)
  const diarizationEntries = catalog.diarization?.entries ?? [];
  lines.push('inline std::string DiarizationPackLanguageStem(const std::string& modelKey) {');
  lines.push('    return SpeakerEmbeddingPackLanguageStem(modelKey);');
  lines.push('}');
  lines.push('');
  lines.push('inline const std::vector<PublicLanguageRow>& DiarizationPackRowsForModelKey(');
  lines.push('    const std::string& modelKey) {');
  lines.push('    static const std::unordered_map<std::string, std::vector<PublicLanguageRow>> kById = {');
  for (const entry of diarizationEntries) {
    const id = String(entry.id).toLowerCase();
    lines.push(
      `        {${cppString(id)}, ${cppRowArray(rowsFromTtsHints(entry.hints))}},`
    );
  }
  lines.push('    };');
  lines.push('    static const std::vector<PublicLanguageRow> kEmpty;');
  lines.push('    if (modelKey.empty()) return kEmpty;');
  lines.push('    const std::string stem = DiarizationPackLanguageStem(modelKey);');
  lines.push('    const auto byId = kById.find(stem);');
  lines.push('    if (byId != kById.end()) return byId->second;');
  lines.push('    const auto byRaw = kById.find(modelKey);');
  lines.push('    if (byRaw != kById.end()) return byRaw->second;');
  lines.push('    return kEmpty;');
  lines.push('}');
  lines.push('');

  // ModelOptionIdForHint — first-match hint→id for heuristic upgrade
  lines.push('inline std::string ModelOptionIdForHint(');
  lines.push('    const std::string& modelType,');
  lines.push('    const std::string& hint) {');
  lines.push('    if (modelType == "moonshine" || modelType == "moonshine_v2") {');
  lines.push('        return hint;');
  lines.push('    }');
  lines.push('    const auto& rows = SttRowsForModelType(modelType);');
  lines.push('    for (const auto& row : rows) {');
  lines.push('        if (row.iso6391Hint == hint) {');
  lines.push('            return row.id;');
  lines.push('        }');
  lines.push('    }');
  lines.push('    return hint;');
  lines.push('}');
  lines.push('');
  lines.push('} // namespace sherpaonnx::model_language_catalog');
  lines.push('');
  return lines.join('\n');
}

/**
 * Build id + stem → languages maps from pack sources.csv.
 * Conflicting stems with different language sets fail the generator.
 *
 * @param {Array<{ modelId: string, languages: string[] }>} sources
 * @param {(id: string) => string} stemFn
 * @param {string} label
 */
function buildPackLanguageMaps(sources, stemFn, label) {
  /** @type {Record<string, string[]>} */
  const byId = {};
  /** @type {Record<string, string[]>} */
  const byStem = {};
  for (const source of sources) {
    const id = source.modelId.toLowerCase();
    const langs = [...(source.languages ?? [])];
    byId[id] = langs;
    const stem = stemFn(id);
    if (!stem) continue;
    const existing = byStem[stem];
    if (
      existing &&
      JSON.stringify(existing) !== JSON.stringify(langs)
    ) {
      throw new Error(
        `${label} sources.csv stem conflict for '${stem}': ` +
          `${JSON.stringify(existing)} vs ${JSON.stringify(langs)}`
      );
    }
    byStem[stem] = langs;
  }
  /** Deterministic key order for generated diffs. */
  const sortRecord = (record) =>
    Object.fromEntries(
      Object.keys(record)
        .sort()
        .map((k) => [k, record[k]])
    );
  return { byId: sortRecord(byId), byStem: sortRecord(byStem) };
}

function buildAlignmentPackLanguageMaps(sources) {
  return buildPackLanguageMaps(sources, alignmentPackStem, 'alignment');
}

function buildOcrPackLanguageMaps(sources) {
  return buildPackLanguageMaps(sources, ocrPackStem, 'ocr');
}

function languagesForStemPrefix(byStem, predicate) {
  for (const [stem, langs] of Object.entries(byStem)) {
    if (predicate(stem) && langs.length > 0) {
      return langs;
    }
  }
  return [];
}

function emitTs(catalog, sttHintsByType, alignmentPackLangs, ocrPackLangs) {
  const lines = [];
  lines.push('// GENERATED by scripts/generate-model-language-catalog.mjs — do not edit.');
  lines.push('');
  lines.push("import type { ModelLanguage } from '../types';");
  lines.push('');

  // STT entry exports
  for (const [modelType, spec] of Object.entries(catalog.stt)) {
    if (!spec.entries) continue;
    const constName = sttConstName(modelType);
    const getter = sttGetterName(modelType);
    if (!constName || !getter) continue;
    if (modelType === 'funasr_nano') {
      const { nano, mlt } = spec.pickerVariants;
      lines.push(
        `export const FUNASR_NANO_ENTRIES: readonly ModelLanguage[] = ${JSON.stringify(spec.entries, null, 2)} as const;`
      );
      lines.push('');
      lines.push(
        `export const FUNASR_NANO_LANGUAGES: readonly ModelLanguage[] = ${JSON.stringify(nano, null, 2)} as const;`
      );
      lines.push('');
      lines.push('export function getFunasrNanoLanguages(): readonly ModelLanguage[] {');
      lines.push('  return FUNASR_NANO_LANGUAGES;');
      lines.push('}');
      lines.push('');
      lines.push(
        `export const FUNASR_MLT_NANO_LANGUAGES: readonly ModelLanguage[] = ${JSON.stringify(mlt, null, 2)} as const;`
      );
      lines.push('');
      lines.push('export function getFunasrMltNanoLanguages(): readonly ModelLanguage[] {');
      lines.push('  return FUNASR_MLT_NANO_LANGUAGES;');
      lines.push('}');
      lines.push('');
      continue;
    }
    lines.push(
      `export const ${constName}: readonly ModelLanguage[] = ${JSON.stringify(spec.entries, null, 2)} as const;`
    );
    lines.push('');
    lines.push(`export function ${getter}(): readonly ModelLanguage[] {`);
    lines.push(`  return ${constName};`);
    lines.push('}');
    lines.push('');
  }

  // TTS hints
  lines.push(
    `export const POCKET_TTS_ISO6391_HINTS = ${JSON.stringify(catalog.tts.pocket.hints)} as const;`
  );
  lines.push('');
  const st3 = catalog.tts.supertonic.variants.find((v) => v.modelKeyMatch !== 'default');
  const stLegacy = catalog.tts.supertonic.variants.find((v) => v.modelKeyMatch === 'default');
  lines.push(
    `export const SUPERTONIC3_TTS_ISO6391_HINTS = ${JSON.stringify(st3.hints)} as const;`
  );
  lines.push('');
  lines.push(
    `export const SUPERTONIC_TTS_ISO6391_HINTS = ${JSON.stringify(stLegacy.hints)} as const;`
  );
  lines.push('');
  lines.push('/** True when modelKey denotes Supertonic 3 (not legacy Supertonic bundles). */');
  lines.push('export function isSupertonic3ModelKey(modelKey: string | undefined): boolean {');
  lines.push('  if (!modelKey?.trim()) return false;');
  lines.push('  const lower = modelKey.trim().toLowerCase();');
  lines.push('  if (!lower.includes(\'supertonic\')) return false;');
  lines.push('  return (');
  lines.push('    lower.includes(\'supertonic-3\') ||');
  lines.push('    lower.includes(\'supertonic_3\') ||');
  lines.push('    lower.includes(\'supertonic-v3\') ||');
  lines.push('    /supertonic3(?:[_\\-.]|$)/.test(lower)');
  lines.push('  );');
  lines.push('}');
  lines.push('');

  lines.push('export function iso6391HintsForTtsModelType(');
  lines.push('  modelType: string | undefined,');
  lines.push('  modelKey?: string');
  lines.push('): string[] | undefined {');
  lines.push('  if (!modelType) return undefined;');
  lines.push('  switch (modelType) {');
  lines.push('    case \'pocket\':');
  lines.push('      return [...POCKET_TTS_ISO6391_HINTS];');
  lines.push('    case \'supertonic\':');
  lines.push('      if (isSupertonic3ModelKey(modelKey)) {');
  lines.push('        return [...SUPERTONIC3_TTS_ISO6391_HINTS];');
  lines.push('      }');
  lines.push('      return [...SUPERTONIC_TTS_ISO6391_HINTS];');
  lines.push('    default:');
  lines.push('      return undefined;');
  lines.push('  }');
  lines.push('}');
  lines.push('');

  const wav2vec2Hints = catalog.alignment.wav2vec2.hints;
  const packHints = catalog.alignment.wav2vec2.packHints ?? {};
  const voxpopuliFamilyFallback =
    packHints.voxpopuliFamilyFallback ??
    packHints.voxpopuli ??
    ['de', 'es', 'fr', 'it'];
  const mmsFamilyFallback =
    packHints.mmsFamilyFallback ?? packHints.mms ?? [];
  const xlsrMultilingualHints = languagesForStemPrefix(
    alignmentPackLangs.byStem,
    (stem) => stem.includes('multilingual-56')
  );
  const mmsHintsFromCsv = languagesForStemPrefix(
    alignmentPackLangs.byStem,
    (stem) =>
      stem.includes('mms') &&
      (stem.includes('forced-aligner') || stem.includes('1130'))
  );
  // Empty languages on MMS CSV rows mean "multilingual, not enumerated".
  const mmsHints =
    mmsHintsFromCsv.length > 0 ? mmsHintsFromCsv : mmsFamilyFallback;

  lines.push(
    `export const WAV2VEC2_ALIGNMENT_ISO6391_HINTS = ${JSON.stringify(wav2vec2Hints)} as const;`
  );
  lines.push(
    `export const VOXPOPULI_ALIGNMENT_ISO6391_HINTS = ${JSON.stringify(voxpopuliFamilyFallback)} as const;`
  );
  lines.push(
    `export const MMS_ALIGNMENT_ISO6391_HINTS = ${JSON.stringify(mmsHints)} as const;`
  );
  lines.push(
    `export const XLSR_MULTILINGUAL_ALIGNMENT_ISO6391_HINTS = ${JSON.stringify(xlsrMultilingualHints)} as const;`
  );
  // Back-compat alias: multilingual XLSR family only (never mono xlsr fine-tunes).
  lines.push(
    'export const XLSR_ALIGNMENT_ISO6391_HINTS = XLSR_MULTILINGUAL_ALIGNMENT_ISO6391_HINTS;'
  );
  lines.push(
    `export const ALIGNMENT_PACK_ISO6391_HINTS_BY_ID: Readonly<Record<string, readonly string[]>> = ${JSON.stringify(alignmentPackLangs.byId, null, 2)} as const;`
  );
  lines.push(
    `export const ALIGNMENT_PACK_ISO6391_HINTS_BY_STEM: Readonly<Record<string, readonly string[]>> = ${JSON.stringify(alignmentPackLangs.byStem, null, 2)} as const;`
  );
  lines.push('');
  lines.push('const ALIGNMENT_PACK_QUANT_SUFFIX_RE =');
  lines.push(
    "  /-(int8|fp16|fp32|q4f16|q4|uint8|bnb4|quantized)$/;"
  );
  lines.push('');
  lines.push('/** Strip quant / trailing -base for pack language lookup. */');
  lines.push('export function alignmentPackLanguageStem(modelKey: string): string {');
  lines.push("  let stem = (modelKey ?? '').trim().toLowerCase();");
  lines.push('  stem = stem.replace(ALIGNMENT_PACK_QUANT_SUFFIX_RE, \'\');');
  lines.push("  if (stem.endsWith('-base')) {");
  lines.push("    stem = stem.slice(0, -'-base'.length);");
  lines.push('  }');
  lines.push('  return stem;');
  lines.push('}');
  lines.push('');
  lines.push('export function iso6391HintsForAlignmentModelType(');
  lines.push('  modelType: string | undefined,');
  lines.push('  modelKey?: string');
  lines.push('): string[] | undefined {');
  lines.push('  const type = (modelType ?? \'\').trim().toLowerCase();');
  lines.push('  const key = (modelKey ?? \'\').trim().toLowerCase();');
  lines.push('');
  lines.push('  // 1–2) Pack-first from sources.csv (exact id, then stem).');
  lines.push('  if (key) {');
  lines.push('    const byId = ALIGNMENT_PACK_ISO6391_HINTS_BY_ID[key];');
  lines.push('    if (byId) {');
  lines.push('      return [...byId];');
  lines.push('    }');
  lines.push('    const stem = alignmentPackLanguageStem(key);');
  lines.push('    const byStem = ALIGNMENT_PACK_ISO6391_HINTS_BY_STEM[stem];');
  lines.push('    if (byStem) {');
  lines.push('      return [...byStem];');
  lines.push('    }');
  lines.push('  }');
  lines.push('');
  lines.push('  // 3) Family fallbacks only for explicit multilingual markers.');
  lines.push(
    '  // Never map bare "xlsr" → multilingual list (mono fine-tunes also contain xlsr).'
  );
  lines.push(
    '  if (key.includes(\'mms\') && (key.includes(\'forced-aligner\') || key.includes(\'1130\'))) {'
  );
  lines.push('    return [...MMS_ALIGNMENT_ISO6391_HINTS];');
  lines.push('  }');
  lines.push('  if (key.includes(\'multilingual-56\')) {');
  lines.push('    return [...XLSR_MULTILINGUAL_ALIGNMENT_ISO6391_HINTS];');
  lines.push('  }');
  lines.push('  if (key.includes(\'voxpopuli\')) {');
  lines.push('    return [...VOXPOPULI_ALIGNMENT_ISO6391_HINTS];');
  lines.push('  }');
  lines.push('');
  lines.push(
    '  // 4) Default EN only for type-only queries or known EN base packs.'
  );
  lines.push(
    '  // Do not treat every "wav2vec" substring as English (mono XLSR fine-tunes).'
  );
  lines.push("  if (!key && (type === 'wav2vec2' || type === 'auto')) {");
  lines.push('    return [...WAV2VEC2_ALIGNMENT_ISO6391_HINTS];');
  lines.push('  }');
  lines.push(
    "  if (key.includes('960h') || key.includes('wav2vec2-base')) {"
  );
  lines.push('    return [...WAV2VEC2_ALIGNMENT_ISO6391_HINTS];');
  lines.push('  }');
  lines.push('  return undefined;');
  lines.push('}');
  lines.push('');

  // OCR family + pack maps
  const ppocrEntries = catalog.ocr.ppocr.entries;
  const ppocrHints = catalog.ocr.ppocr.hints;
  lines.push(
    `export const PPOCR_LANGUAGES: readonly ModelLanguage[] = ${JSON.stringify(ppocrEntries, null, 2)} as const;`
  );
  lines.push('');
  lines.push('export function getPpocrLanguages(): readonly ModelLanguage[] {');
  lines.push('  return PPOCR_LANGUAGES;');
  lines.push('}');
  lines.push('');
  lines.push(
    `export const PPOCR_ISO6391_HINTS = ${JSON.stringify(ppocrHints)} as const;`
  );
  // Emit family-level entries, getter, and hints for each OCR family (excluding ppocr, already emitted).
  for (const [family, spec] of Object.entries(catalog.ocr)) {
    if (family === 'ppocr') continue;
    if (spec.entries) {
      const upper = family.toUpperCase();
      const camel = family.charAt(0).toUpperCase() + family.slice(1);
      lines.push(
        `export const ${upper}_LANGUAGES: readonly ModelLanguage[] = ${JSON.stringify(spec.entries, null, 2)} as const;`
      );
      lines.push('');
      lines.push(`export function get${camel}Languages(): readonly ModelLanguage[] {`);
      lines.push(`  return ${upper}_LANGUAGES;`);
      lines.push('}');
      lines.push('');
    }
    if (spec.hints) {
      const constName = `${family.toUpperCase()}_ISO6391_HINTS`;
      lines.push(
        `export const ${constName} = ${JSON.stringify(spec.hints)} as const;`
      );
    }
  }
  lines.push(
    `export const OCR_PACK_ISO6391_HINTS_BY_ID: Readonly<Record<string, readonly string[]>> = ${JSON.stringify(ocrPackLangs.byId, null, 2)} as const;`
  );
  lines.push(
    `export const OCR_PACK_ISO6391_HINTS_BY_STEM: Readonly<Record<string, readonly string[]>> = ${JSON.stringify(ocrPackLangs.byStem, null, 2)} as const;`
  );
  lines.push('');
  lines.push('const OCR_PACK_QUANT_SUFFIX_RE =');
  lines.push(
    "  /-(int8|fp16|fp32|q4f16|q4|uint8|bnb4|quantized)$/;"
  );
  lines.push('');
  lines.push('/** Strip archive / quant suffixes for OCR pack language lookup. */');
  lines.push('export function ocrPackLanguageStem(modelKey: string): string {');
  lines.push("  let stem = (modelKey ?? '').trim().toLowerCase();");
  lines.push("  stem = stem.replace(/\\.tar\\.(bz2|gz|zst)$/i, '');");
  lines.push('  stem = stem.replace(OCR_PACK_QUANT_SUFFIX_RE, \'\');');
  lines.push('  return stem;');
  lines.push('}');
  lines.push('');
  lines.push('export function iso6391HintsForOcrModelType(');
  lines.push('  modelType: string | undefined,');
  lines.push('  modelKey?: string');
  lines.push('): string[] | undefined {');
  lines.push('  const type = (modelType ?? \'\').trim().toLowerCase();');
  lines.push('  const key = (modelKey ?? \'\').trim().toLowerCase();');
  lines.push('');
  lines.push('  // 1–2) Pack-first from ocr sources.csv (exact id, then stem).');
  lines.push('  if (key) {');
  lines.push('    const byId = OCR_PACK_ISO6391_HINTS_BY_ID[key];');
  lines.push('    if (byId && byId.length > 0) {');
  lines.push('      return [...byId];');
  lines.push('    }');
  lines.push('    const stem = ocrPackLanguageStem(key);');
  lines.push('    const byStem = OCR_PACK_ISO6391_HINTS_BY_STEM[stem];');
  lines.push('    if (byStem && byStem.length > 0) {');
  lines.push('      return [...byStem];');
  lines.push('    }');
  lines.push('  }');
  lines.push('');
  // Emit family fallback branches for each OCR family with hints (excluding ppocr).
  for (const [family, spec] of Object.entries(catalog.ocr)) {
    if (family === 'ppocr') continue;
    if (spec.hints) {
      const constName = `${family.toUpperCase()}_ISO6391_HINTS`;
      lines.push(`  // 3a) ${family} family fallback`);
      lines.push(`  if (type === '${family}') {`);
      lines.push(`    return [...${constName}];`);
      lines.push('  }');
    }
  }
  lines.push("  // 3b) ppocr / auto / type-only fallback.");
  lines.push("  if (!key || type === 'ppocr' || type === 'auto' || type === '') {");
  lines.push('    if (type === \'ppocr\' || type === \'auto\' || (!type && !key)) {');
  lines.push('      return [...PPOCR_ISO6391_HINTS];');
  lines.push('    }');
  lines.push('  }');
  lines.push("  if (type === 'ppocr') {");
  lines.push('    return [...PPOCR_ISO6391_HINTS];');
  lines.push('  }');
  lines.push('  return undefined;');
  lines.push('}');
  lines.push('');

  lines.push('const STT_ENTRIES: Readonly<Record<string, readonly ModelLanguage[]>> = {');
  for (const [modelType, spec] of Object.entries(catalog.stt)) {
    if (!spec.entries) continue;
    const constName = sttConstName(modelType);
    if (!constName) continue;
    if (modelType === 'funasr_nano') {
      lines.push(`  ${cppString(modelType)}: FUNASR_NANO_ENTRIES,`);
      continue;
    }
    lines.push(`  ${cppString(modelType)}: ${constName},`);
  }
  lines.push('};');
  lines.push('');
  lines.push('export function sttModelLanguagesForModelType(');
  lines.push('  modelType: string | undefined');
  lines.push('): readonly ModelLanguage[] | undefined {');
  lines.push('  if (!modelType) return undefined;');
  lines.push('  return STT_ENTRIES[modelType];');
  lines.push('}');
  lines.push('');

  lines.push('export function iso6391HintsForSttModelType(');
  lines.push('  modelType: string | undefined');
  lines.push('): string[] | undefined {');
  lines.push('  if (!modelType) return undefined;');
  lines.push('  const hints = STT_HINTS[modelType];');
  lines.push('  return hints ? [...hints] : undefined;');
  lines.push('}');
  lines.push('');
  lines.push('const STT_HINTS: Readonly<Record<string, readonly string[]>> = {');
  for (const [modelType, hints] of Object.entries(sttHintsByType)) {
    lines.push(`  ${cppString(modelType)}: ${JSON.stringify(hints)},`);
  }
  lines.push('};');
  lines.push('');
  lines.push(`export const CATALOG_VERSION = ${catalog.version};`);
  lines.push('');
  return lines.join('\n');
}

async function main() {
  const catalog = JSON.parse(fs.readFileSync(CATALOG_PATH, 'utf8'));
  validateCatalog(catalog);

  const alignmentSources = await readSources(ALIGNMENT_SOURCES_CSV);
  const alignmentPackLangs = buildAlignmentPackLanguageMaps(alignmentSources);
  const ocrSources = await readOcrSources(OCR_SOURCES_CSV);
  const ocrPackLangs = buildOcrPackLanguageMaps(ocrSources);

  const sttRowsByType = {};
  const sttHintsByType = {};
  for (const [modelType, spec] of Object.entries(catalog.stt)) {
    const rows = rowsFromSttSpec(spec);
    if (rows.length > 0) {
      sttRowsByType[modelType] = rows;
      sttHintsByType[modelType] = hintsFromRows(rows);
    }
  }

  // Validate unique hints per model type (for filter/chip use)
  for (const hints of Object.values(sttHintsByType)) {
    const seen = new Set();
    for (const h of hints) {
      if (seen.has(h)) {
        throw new Error(`Duplicate STT hint: ${h}`);
      }
      seen.add(h);
    }
  }

  fs.mkdirSync(path.dirname(CPP_OUT), { recursive: true });
  fs.mkdirSync(path.dirname(TS_OUT), { recursive: true });
  fs.writeFileSync(CPP_OUT, emitCpp(catalog, sttRowsByType, ocrPackLangs));
  fs.writeFileSync(
    TS_OUT,
    emitTs(catalog, sttHintsByType, alignmentPackLangs, ocrPackLangs)
  );
  console.log(`Wrote ${CPP_OUT}`);
  console.log(`Wrote ${TS_OUT}`);
  console.log(
    `Alignment pack language hints: ${Object.keys(alignmentPackLangs.byId).length} ids, ${Object.keys(alignmentPackLangs.byStem).length} stems`
  );
  console.log(
    `OCR pack language hints: ${Object.keys(ocrPackLangs.byId).length} ids, ${Object.keys(ocrPackLangs.byStem).length} stems`
  );
}

main().catch((error) => {
  const message = error instanceof Error ? error.message : String(error);
  console.error(message);
  process.exit(1);
});
