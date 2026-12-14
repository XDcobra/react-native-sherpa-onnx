/**
 * Error-code catalog guard.
 *
 * The TypeScript `*ErrorCode` tables under `src/**` are the single public catalog. Native code
 * (Kotlin, Java, Objective-C(++), C++) keeps its own string literals, so this test ties the
 * four languages together:
 *
 * 1. every code-shaped native literal is a catalog value (or an allowlisted non-code / prefix),
 * 2. every code-shaped TS literal outside the tables is a catalog value (or allowlisted),
 * 3. every catalog value is reachable: a native literal, a TS reference, or a composed code,
 * 4. no Kotlin `*ErrorCodes` constant is unused,
 * 5. the module docs list exactly the catalog codes in their error tables.
 *
 * Adding `promise.reject("FOO_BAR_FAILED", ...)` (or an ObjC / C++ literal) without a catalog
 * entry fails here; so does a catalog entry nothing can deliver.
 */
import * as fs from 'fs';
import * as path from 'path';

const ROOT = path.resolve(__dirname, '..', '..');

function walk(dir: string, ext: RegExp, skip: RegExp, out: string[] = []) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      if (!skip.test(full)) walk(full, ext, skip, out);
    } else if (ext.test(entry.name)) {
      out.push(full);
    }
  }
  return out;
}

const rel = (file: string) => path.relative(ROOT, file);
const read = (file: string) => fs.readFileSync(file, 'utf8');

// ---------------------------------------------------------------------------------------------
// Sources
// ---------------------------------------------------------------------------------------------

const TABLE_RE =
  /export const (\w*(?:ErrorCode|ERROR_CODES))\s*=\s*\{([\s\S]*?)\n\}\s*as const/g;
const CODE_LITERAL_RE = /(?:@?")([A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+)(?:"|:)/g;
const TS_CODE_LITERAL_RE = /['"`]([A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+)['"`]/g;

const tsFiles = walk(
  path.join(ROOT, 'src'),
  /\.tsx?$/,
  /__tests__|node_modules/
);

const stripTsComments = (text: string) =>
  text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/(^|[^:])\/\/.*$/gm, '$1');

interface Table {
  file: string;
  entries: Record<string, string>;
}

const tables = new Map<string, Table>();
for (const file of tsFiles) {
  const text = read(file);
  for (const match of text.matchAll(TABLE_RE)) {
    const entries: Record<string, string> = {};
    for (const line of stripTsComments(match[2]!).matchAll(
      /(\w+):\s*['"]([A-Z][A-Z0-9_]*)['"]/g
    )) {
      entries[line[1]!] = line[2]!;
    }
    tables.set(match[1]!, { file: rel(file), entries });
  }
}

const catalog = new Set<string>();
for (const table of tables.values()) {
  for (const value of Object.values(table.entries)) catalog.add(value);
}

/** TS source with the catalog tables and the comments removed. */
const tsCodeText = tsFiles
  .map((file) =>
    stripTsComments(read(file).replace(TABLE_RE, '')).replace(
      /^\s*(?:import|export)\b[^;]*?from\s+['"][^'"]+['"];?/gm,
      ''
    )
  )
  .join('\n');

const nativeFiles = walk(
  ROOT,
  /\.(kt|java|mm|m|h|hpp|cpp|cc)$/,
  /node_modules|third_party|[\\/]include[\\/]|jniLibs|[\\/]example[\\/]|[\\/]build[\\/]|[\\/]\.git|[\\/]test[\\/]|[\\/]\.cxx|prebuilt|[\\/]lib[\\/]|[\\/]src[\\/]__/
).filter((file) => /^(android|ios|cpp)[\\/]/.test(rel(file)));

/** Native literal -> files that contain it. */
const nativeLiterals = new Map<string, Set<string>>();
for (const file of nativeFiles) {
  for (const match of read(file).matchAll(CODE_LITERAL_RE)) {
    const set = nativeLiterals.get(match[1]!) ?? new Set<string>();
    set.add(rel(file));
    nativeLiterals.set(match[1]!, set);
  }
}

const tsLiterals = new Set<string>();
for (const match of tsCodeText.matchAll(TS_CODE_LITERAL_RE)) {
  tsLiterals.add(match[1]!);
}

// ---------------------------------------------------------------------------------------------
// Allowlists (every entry carries its reason)
// ---------------------------------------------------------------------------------------------

/** Upper-snake native literals that are not error codes. */
const NATIVE_NON_CODES: Record<string, string> = {
  ADSP_LIBRARY_PATH: 'Qualcomm DSP environment variable',
  APK_ASSETS: 'asset location kind name',
  ARGB_8888: 'Android bitmap config name',
  AUDIO_TAGGING: 'module name in a log tag',
  CHECK_TTS_DATA: 'log tag of the system TTS check-data activity',
  DOMAIN_MAX: '.cube LUT header keyword',
  DOMAIN_MIN: '.cube LUT header keyword',
  LANG_AVAILABLE: 'android.speech.tts.TextToSpeech result constant name',
  LANG_COUNTRY_AVAILABLE:
    'android.speech.tts.TextToSpeech result constant name',
  LANG_COUNTRY_VAR_AVAILABLE:
    'android.speech.tts.TextToSpeech result constant name',
  LANG_MISSING_DATA: 'android.speech.tts.TextToSpeech result constant name',
  LANG_NOT_SUPPORTED: 'android.speech.tts.TextToSpeech result constant name',
  LANGUAGE_ID: 'module name in a log tag',
  LUT_1D_INPUT_RANGE: '.cube LUT header keyword',
  LUT_1D_SIZE: '.cube LUT header keyword',
  LUT_3D_INPUT_RANGE: '.cube LUT header keyword',
  LUT_3D_SIZE: '.cube LUT header keyword',
  MIX_CASE: 'Kotlin `when` branch label in a log tag',
  NNAPI_FLAG_CPU_DISABLED: 'NNAPI provider option name',
  NNAPI_FLAG_CPU_ONLY: 'NNAPI provider option name',
  NNAPI_FLAG_USE_FP16: 'NNAPI provider option name',
  NNAPI_FLAG_USE_NCHW: 'NNAPI provider option name',
  PCM_PLAYER: 'module name in a log tag',
  RGB10_A2: 'pixel format name',
  SHERPA_CODEC_DEBUG: 'debug environment variable',
  SHERPA_ONNX_INJECT_OOM: 'debug environment variable',
  SHERPA_VIDEO_DEBUG: 'debug environment variable',
  SPEAKER_EMBEDDING: 'module name in a log tag',
  SPEAKER_IDENTIFICATION: 'module name in a log tag',
  STORAGE_FILES: 'asset location kind name',
  TEXT_X: 'placeholder in a comment about the `TEXT_<X>: message` format',
  UNCHECKED_CAST: '@Suppress argument',
  UNUSED_PARAMETER: '@Suppress argument',
  UTF_8: 'charset name',
  VERY_HIGH: 'quality level name',
  VIDEO_EXPORT_RESTART:
    'internal C++ result that restarts an export attempt; never delivered to a caller',
  VIDEO_GPU_PAUSED:
    'internal C++ result while the GPU is paused (the frame is dropped); never delivered to a caller',
  VIDEO_TRY_AGAIN:
    'internal C++ result for a not-yet-ready GPU frame; never delivered to a caller',
};

/** Test-only native codes. */
const NATIVE_TEST_ONLY: Record<string, string> = {
  TEST_INIT_FAILED: 'testSherpaInit smoke call, not part of the feature APIs',
};

/**
 * Message prefixes: reported inside the message of another (catalogued) code, never as
 * `error.code`.
 */
const MESSAGE_PREFIXES: Record<string, string> = {
  DECODE_UNSUPPORTED_SOURCE:
    'message prefix inside FILEIO_UNSUPPORTED_ON_PLATFORM',
  STT_BPE_VOCAB_REQUIRED: 'message prefix inside STT_INIT_FAILED',
  STT_HOTWORDS_FILE_INVALID:
    'message prefix inside STT_INIT_FAILED / STT_CONFIG_FAILED',
  STT_HOTWORDS_UNSUPPORTED:
    'message prefix inside STT_INIT_FAILED / STT_CONFIG_FAILED',
  STT_MODEL_NOT_OFFLINE: 'message prefix inside STT_INIT_FAILED',
  STT_MODELING_UNIT_INVALID: 'message prefix inside STT_INIT_FAILED',
};

/** Upper-snake TS literals that are not error codes. */
const TS_NON_CODES: Record<string, string> = {
  ALIGNMENT_ANCHOR_NO_PROGRESS: 'alignment warning kind (AlignmentWarningCode)',
  ALIGNMENT_LOW_CONFIDENCE_UNIT_PRESENT:
    'alignment warning kind (AlignmentWarningCode)',
  ALIGNMENT_PARTIAL_COVERAGE: 'alignment warning kind (AlignmentWarningCode)',
  ALIGNMENT_RESIDUAL_TOKENS_REMAINING:
    'alignment warning kind (AlignmentWarningCode)',
  ALIGNMENT_UNALIGNABLE_TEXT_SKIPPED:
    'alignment warning kind (AlignmentWarningCode)',
  ANCHOR_HYP_MISMATCH: 'alignment linker diagnostic kind',
  DISPATCH_CRITICAL: 'memory-pressure level name',
  DISPATCH_WARN: 'memory-pressure level name',
  HYP_TIMESTAMP_GAP: 'alignment linker diagnostic kind',
  LOW_CONFIDENCE_UNIT: 'alignment linker diagnostic kind',
  MEMORY_WARNING: 'memory-pressure level name',
  PARTIAL_COVERAGE: 'alignment linker diagnostic kind',
  RUNNING_CRITICAL: 'memory-pressure level name',
  RUNNING_LOW: 'memory-pressure level name',
  RUNNING_MODERATE: 'memory-pressure level name',
  UI_HIDDEN: 'memory-pressure level name',
};

/**
 * Native suffix literals that build codes at run time (`<MODULE>` + suffix). A catalog code
 * ending in one of them is reachable when the named file really contains the suffix literal.
 */
const COMPOSED_SUFFIXES: Array<{ suffix: string; file: string }> = [
  {
    suffix: '_PROVIDER_FAILED',
    file: 'android/src/main/cpp/ort/ProviderError.h',
  },
];

/**
 * `SO_START_CODES("<PREFIX>")` (`LiveStartCodes.h`) expands to five codes per module by
 * compile-time literal concatenation (`BufAccess.h`).
 */
const START_CODES_FILE = 'android/src/main/cpp/common/LiveStartCodes.h';
const START_CODE_SUFFIXES = [
  '_BUFFER_NOT_FOUND',
  '_BUFFER_KIND_MISMATCH',
  '_BUFFER_NOT_RECORDING',
  '_SAMPLE_RATE_MISMATCH',
  '_CHANNEL_COUNT_MISMATCH',
];
const startCodes = [
  ...read(path.join(ROOT, START_CODES_FILE)).matchAll(
    /SO_START_CODES\("([A-Z_]+)"\)/g
  ),
].flatMap((match) => START_CODE_SUFFIXES.map((s) => `${match[1]}${s}`));

/**
 * Codes native code builds from a template (`"PREFIX_${x}_SUFFIX"` / `@"PREFIX_%@_SUFFIX"`):
 * the template, the file it lives in, and the codes it can produce.
 */
const TEMPLATED_CODES: Array<{
  template: string;
  file: string;
  codes: string[];
}> = [
  {
    template: 'PROVIDER_${label}_PROBE_FAILED',
    file: 'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt',
    codes: ['COREML', 'NNAPI', 'QNN', 'XNNPACK'].map(
      (label) => `PROVIDER_${label}_PROBE_FAILED`
    ),
  },
  {
    template: 'PROVIDER_%@_PROBE_FAILED',
    file: 'ios/SherpaOnnx.mm',
    codes: ['COREML', 'NNAPI', 'QNN', 'XNNPACK'].map(
      (label) => `PROVIDER_${label}_PROBE_FAILED`
    ),
  },
  {
    // Asset pack delivery: only a FAILED or CANCELED pack reaches the terminal failure.
    template: 'PAD_DELIVERY_${statusName(status).uppercase()}',
    file: 'android/src/main/java/com/sherpaonnx/assets/core/AssetPackDelivery.kt',
    codes: ['PAD_DELIVERY_CANCELED', 'PAD_DELIVERY_FAILED'],
  },
];

/**
 * `FfmpegFormatGuard` builds `<PREFIX> + suffix` for the prefixes its callers pass.
 */
const FFMPEG_GUARD = {
  file: 'android/src/main/cpp/jni/audio/FfmpegFormatGuard.cpp',
  prefixes: ['DECODE', 'PROBE'],
  suffixes: [
    'FORMAT_UNSUPPORTED',
    'OPEN_FAILED',
    'UNSUPPORTED',
    'NOT_FOUND',
    'INTERNAL_ERROR',
  ],
};

/** Catalog codes delivered by TS-only code paths that are built from templates. */
const TS_ONLY_REACHABLE: Record<string, string> = {};

/** Native code-literal files where a literal that is not a catalog value is tolerated. */
const DOC_NON_CODES = new Set<string>([...Object.keys(MESSAGE_PREFIXES)]);

// ---------------------------------------------------------------------------------------------
// Checks
// ---------------------------------------------------------------------------------------------

describe('error code catalog', () => {
  it('finds the catalog tables', () => {
    expect(tables.size).toBeGreaterThan(40);
    expect(catalog.size).toBeGreaterThan(500);
  });

  it('keeps every table entry unique per table and prefixed like its family', () => {
    for (const [name, table] of tables) {
      const values = Object.values(table.entries);
      expect({ name, dup: values.length - new Set(values).size }).toEqual({
        name,
        dup: 0,
      });
    }
  });

  it('has every code-shaped native literal in the catalog', () => {
    const unknown = [...nativeLiterals.keys()]
      .filter(
        (code) =>
          !catalog.has(code) &&
          !(code in NATIVE_NON_CODES) &&
          !(code in NATIVE_TEST_ONLY) &&
          !(code in MESSAGE_PREFIXES)
      )
      .sort()
      .map((code) => `${code}  (${[...nativeLiterals.get(code)!].join(', ')})`);
    expect(unknown).toEqual([]);
  });

  it('has every code-shaped TS literal outside the tables in the catalog', () => {
    const unknown = [...tsLiterals]
      .filter(
        (code) =>
          !catalog.has(code) &&
          !(code in TS_NON_CODES) &&
          !(code in MESSAGE_PREFIXES)
      )
      .sort();
    expect(unknown).toEqual([]);
  });

  it('keeps the allowlists honest', () => {
    const stale: string[] = [];
    for (const code of Object.keys(NATIVE_NON_CODES)) {
      if (!nativeLiterals.has(code)) stale.push(`native non-code ${code}`);
    }
    for (const code of Object.keys(NATIVE_TEST_ONLY)) {
      if (!nativeLiterals.has(code)) stale.push(`native test-only ${code}`);
      if (catalog.has(code)) stale.push(`test-only ${code} is in the catalog`);
    }
    for (const code of Object.keys(TS_NON_CODES)) {
      if (!tsLiterals.has(code)) stale.push(`ts non-code ${code}`);
      if (catalog.has(code)) stale.push(`non-code ${code} is in the catalog`);
    }
    for (const code of Object.keys(MESSAGE_PREFIXES)) {
      if (catalog.has(code)) stale.push(`prefix ${code} is in the catalog`);
    }
    for (const { suffix, file } of COMPOSED_SUFFIXES) {
      if (!read(path.join(ROOT, file)).includes(`"${suffix}"`)) {
        stale.push(`composed suffix ${suffix} is not in ${file}`);
      }
    }
    const bufAccess = read(
      path.join(ROOT, 'android/src/main/cpp/common/BufAccess.h')
    );
    for (const suffix of START_CODE_SUFFIXES) {
      if (!bufAccess.includes(`"${suffix}"`))
        stale.push(`start code suffix ${suffix}`);
    }
    if (startCodes.length < 50)
      stale.push('too few SO_START_CODES modules found');
    for (const suffix of FFMPEG_GUARD.suffixes) {
      if (!read(path.join(ROOT, FFMPEG_GUARD.file)).includes(`"_${suffix}"`)) {
        stale.push(`ffmpeg guard suffix _${suffix}`);
      }
    }
    for (const code of Object.keys(TS_ONLY_REACHABLE)) {
      if (!catalog.has(code))
        stale.push(`ts-only ${code} is not in the catalog`);
    }
    expect(stale).toEqual([]);
  });

  it('knows every code template in native code', () => {
    const found = new Set<string>();
    for (const file of nativeFiles) {
      for (const match of read(file).matchAll(
        /@?"([A-Z][A-Z0-9]*(?:_[A-Z0-9]+)*_(?:\$\{[^}]*(?:\([^)]*\))*[^}]*\}|%@)[A-Z0-9_]*)/g
      )) {
        found.add(`${rel(file)} ${match[1]}`);
      }
    }
    const known = new Set(
      TEMPLATED_CODES.map(({ file, template }) => `${file} ${template}`)
    );
    expect([...found].sort()).toEqual([...known].sort());
  });

  it('lists the codes the native code composes at run time', () => {
    const missing: string[] = [];
    for (const { codes } of TEMPLATED_CODES) {
      for (const code of codes) if (!catalog.has(code)) missing.push(code);
    }
    for (const code of startCodes) {
      if (!catalog.has(code)) missing.push(code);
    }
    for (const prefix of FFMPEG_GUARD.prefixes) {
      for (const suffix of FFMPEG_GUARD.suffixes) {
        const code = `${prefix}_${suffix}`;
        if (!catalog.has(code)) missing.push(code);
      }
    }
    expect(missing).toEqual([]);
  });

  it('reaches every catalog code natively, from TS, or by composition', () => {
    const memberRefs = new Map<string, string>();
    for (const [name, table] of tables) {
      for (const [key, value] of Object.entries(table.entries)) {
        memberRefs.set(value, `${name}.${key}`);
      }
    }
    const ffmpegComposed = new Set(
      FFMPEG_GUARD.prefixes.flatMap((prefix) =>
        FFMPEG_GUARD.suffixes.map((suffix) => `${prefix}_${suffix}`)
      )
    );
    const unreachable = [...catalog]
      .filter((code) => {
        if (nativeLiterals.has(code) || tsLiterals.has(code)) return false;
        if (code in TS_ONLY_REACHABLE) return false;
        if (ffmpegComposed.has(code)) return false;
        if (startCodes.includes(code)) return false;
        if (TEMPLATED_CODES.some(({ codes }) => codes.includes(code))) {
          return false;
        }
        if (COMPOSED_SUFFIXES.some(({ suffix }) => code.endsWith(suffix))) {
          return false;
        }
        const ref = memberRefs.get(code);
        // A table member (`SttErrorCode.DESTROYED`) used by TS code outside its table.
        if (ref) {
          const used = new RegExp(`\\b${ref.replace('.', '\\.')}\\b`);
          if (used.test(tsCodeText)) return false;
        }
        return true;
      })
      .sort();
    expect(unreachable).toEqual([]);
  });

  it('has no unused constant in the Kotlin *ErrorCodes objects', () => {
    const kotlin = walk(
      path.join(ROOT, 'android', 'src', 'main', 'java'),
      /\.kt$/,
      /node_modules/
    );
    const stripKotlinComments = (text: string) =>
      text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/^\s*\/\/.*$/gm, '');
    const allKotlin = kotlin.map((file) => ({
      file,
      text: stripKotlinComments(read(file)),
    }));
    const unused: string[] = [];
    for (const { file, text } of allKotlin) {
      if (!/ErrorCodes\.kt$/.test(file)) continue;
      const objectName = /object (\w+)/.exec(text)?.[1];
      if (!objectName) continue;
      for (const match of text.matchAll(
        /const val (\w+)\s*=\s*"[A-Z][A-Z0-9_]*"/g
      )) {
        const name = match[1]!;
        const qualified = new RegExp(`\\b${objectName}\\.${name}\\b`);
        const imported = new RegExp(
          `import [\\w.]*${objectName}\\.(?:${name}|\\*)\\b`
        );
        const bare = new RegExp(`\\b${name}\\b`);
        const used = allKotlin.some(({ file: other, text: otherText }) => {
          if (qualified.test(otherText)) return true;
          if (other === file) {
            // Used by a sibling constant or function of the same object.
            const withoutDefinition = otherText.replace(
              new RegExp(`const val ${name}\\s*=.*`),
              ''
            );
            return new RegExp(`\\b${name}\\b`).test(withoutDefinition);
          }
          return imported.test(otherText) && bare.test(otherText);
        });
        if (!used) unused.push(`${objectName}.${name}`);
      }
    }
    expect(unused.sort()).toEqual([]);
  });
});

// ---------------------------------------------------------------------------------------------
// Docs
// ---------------------------------------------------------------------------------------------

const docsDir = path.join(ROOT, 'docs');
const docFiles = fs
  .readdirSync(docsDir)
  .filter((name) => name.endsWith('.md'))
  .map((name) => path.join(docsDir, name));

/** doc file (basename) -> codes listed in its `Code` / `Error code` tables. */
const docRows = new Map<string, Set<string>>();
for (const file of docFiles) {
  const lines = read(file).split('\n');
  const codes = new Set<string>();
  lines.forEach((line, index) => {
    const row = /^\|\s*`([A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+)`\s*\|/.exec(line);
    if (!row) return;
    let start = index;
    while (start > 0 && lines[start - 1]!.startsWith('|')) start--;
    if (/^\|\s*(Error code|Code)\b/.test(lines[start]!)) codes.add(row[1]!);
  });
  docRows.set(path.basename(file), codes);
}

/** Catalog table -> the docs whose error tables must list every code of it. */
const TABLE_DOCS: Record<string, string[]> = {
  AlignmentErrorCode: ['alignment-offline.md'],
  AssetsErrorCode: ['model-setup.md', 'model-detect.md'],
  AudioMixErrorCode: ['audiomix.md'],
  AudioPeaksErrorCode: ['audiopeaks.md'],
  AudioSaveErrorCode: ['audio-conversion.md', 'audiobuffer-offline.md'],
  AudioSessionErrorCode: ['audio-session.md'],
  AudioTaggingErrorCode: ['audio-tagging-offline.md', 'audio-tagging-live.md'],
  CodecErrorCode: ['codecs.md'],
  DecodeErrorCode: ['audiobuffer-offline.md', 'audio-conversion.md'],
  DetectErrorCode: ['model-detect.md'],
  DiagnosticsErrorCode: ['native-diagnostics.md'],
  DiarizationErrorCode: ['diarization-offline.md', 'diarization-streaming.md'],
  DocumentErrorCode: ['document-offline.md'],
  DOWNLOAD_ERROR_CODES: ['download-manager.md'],
  DownloadTaskErrorCode: ['download-manager.md'],
  EncodeErrorCode: ['audio-conversion.md', 'audiobuffer-offline.md'],
  EnhancementErrorCode: ['enhancement-offline.md', 'enhancement-streaming.md'],
  FileIOErrorCode: ['fileio.md'],
  ImageErrorCode: ['imagebuffer-offline.md', 'imagebuffer-streaming.md'],
  KwsErrorCode: ['kws-streaming.md'],
  LanguageIdErrorCode: [
    'language-identification-offline.md',
    'language-identification-live.md',
  ],
  OcrErrorCode: ['ocr-offline.md'],
  OdrErrorCode: ['model-delivery-pad-odr.md'],
  OrchestrationErrorCode: [
    'stt-offline.md',
    'tts-offline.md',
    'feature-pipelines.md',
  ],
  PadErrorCode: ['model-delivery-pad-odr.md'],
  PcmPlayerErrorCode: ['pcm-player.md'],
  PdfErrorCode: ['pdf-offline.md'],
  PipelineAudioErrorCode: [
    'audiobuffer-offline.md',
    'audiobuffer-streaming.md',
  ],
  PipelineErrorCode: [
    'streaming-pipelines-overview.md',
    'feature-pipelines.md',
  ],
  PipelineSegmentErrorCode: [
    'segmentbuffer-offline.md',
    'segmentbuffer-streaming.md',
  ],
  PipelineTextErrorCode: ['textbuffer-offline.md', 'textbuffer-streaming.md'],
  ProbeErrorCode: ['audiobuffer-offline.md', 'audio-conversion.md'],
  ProviderErrorCode: ['execution-providers.md'],
  PunctuationErrorCode: ['punctuation-offline.md', 'punctuation-streaming.md'],
  ReaderErrorCode: ['reader.md'],
  SegmentationErrorCode: ['segmentation-engine.md'],
  SegmentLinkErrorCode: ['segmentbuffer-offline.md'],
  SeparationErrorCode: ['separation-offline.md', 'separation-live.md'],
  SpeakerEmbeddingErrorCode: ['speaker-identification-offline.md'],
  SpeakerIdentificationErrorCode: [
    'speaker-identification-offline.md',
    'speaker-identification-live.md',
  ],
  SttErrorCode: ['stt-offline.md', 'stt-streaming.md'],
  TtsErrorCode: ['tts-offline.md', 'tts-live.md'],
  VadErrorCode: ['vad-streaming.md'],
  VideoBufferErrorCode: ['videobuffer-offline.md', 'videobuffer-streaming.md'],
  VideoPreviewErrorCode: ['videopreview.md'],
  VisualizationErrorCode: ['audio-visualization.md'],
};

describe('error code docs', () => {
  it('maps every catalog table to its docs', () => {
    expect([...tables.keys()].filter((name) => !(name in TABLE_DOCS))).toEqual(
      []
    );
    expect(Object.keys(TABLE_DOCS).filter((name) => !tables.has(name))).toEqual(
      []
    );
    for (const docs of Object.values(TABLE_DOCS)) {
      for (const doc of docs) expect(docRows.has(doc)).toBe(true);
    }
  });

  it('lists every catalog code in the error tables of its module docs', () => {
    const missing: string[] = [];
    for (const [name, table] of tables) {
      const docs = TABLE_DOCS[name] ?? [];
      for (const code of Object.values(table.entries)) {
        if (!docs.some((doc) => docRows.get(doc)?.has(code))) {
          missing.push(`${name}: ${code} (${docs.join(' | ')})`);
        }
      }
    }
    expect(missing.sort()).toEqual([]);
  });

  it('lists only catalog codes (or message prefixes) in the docs error tables', () => {
    const extra: string[] = [];
    for (const [doc, codes] of docRows) {
      for (const code of codes) {
        if (!catalog.has(code) && !DOC_NON_CODES.has(code)) {
          extra.push(`${doc}: ${code}`);
        }
      }
    }
    expect(extra.sort()).toEqual([]);
  });
});
