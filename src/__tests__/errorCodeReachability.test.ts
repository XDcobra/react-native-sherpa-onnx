/**
 * Error-code catalog guard.
 *
 * The TypeScript `*ErrorCode` tables under `src/**` are the single public catalog. Native code
 * (Kotlin, Java, Objective-C(++), C++) keeps its own string literals, so this test ties the
 * four languages together:
 *
 * 1. every code-shaped native literal is a catalog value (or an allowlisted non-code / prefix),
 * 2. every code-shaped TS literal outside the tables is a catalog value (or allowlisted),
 * 3. every catalog value is reachable: a native literal, a TS reference that delivers it (a
 *    comparison does not), or a composed code; the start codes of a module are the ones its
 *    start spec can really produce (derived from the Kotlin and iOS specs, checked against an
 *    explicit per-module map),
 * 4. a definition is not a use: no unused Kotlin, Java, Objective-C or C++ code constant,
 * 5. every native literal that builds a code at run time is registered with its file,
 * 6. the module docs list exactly the catalog codes of the tables mapped to them.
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

/**
 * Removes the comments of C-like source (C, C++, Objective-C(++), Java, Kotlin, Swift, TS) and
 * keeps the string and character literals, so a `//` inside a string survives. Newlines stay,
 * so a position keeps its line.
 */
function stripComments(text: string): string {
  let out = '';
  const n = text.length;
  let i = 0;
  while (i < n) {
    const c = text[i]!;
    const d = text[i + 1];
    if (c === '/' && d === '/') {
      while (i < n && text[i] !== '\n') i++;
    } else if (c === '/' && d === '*') {
      const end = text.indexOf('*/', i + 2);
      const stop = end < 0 ? n : end + 2;
      out += text.slice(i, stop).replace(/[^\n]/g, ' ');
      i = stop;
    } else if (c === '"' && text.startsWith('"""', i)) {
      const end = text.indexOf('"""', i + 3);
      const stop = end < 0 ? n : end + 3;
      out += text.slice(i, stop);
      i = stop;
    } else if (c === '"' && text[i - 1] === 'R' && text[i + 1] === '(') {
      const end = text.indexOf(')"', i + 2);
      const stop = end < 0 ? n : end + 2;
      out += text.slice(i, stop);
      i = stop;
    } else if (c === '"' || c === '`' || c === "'") {
      // A C++14 digit separator (`25'000`) is not a character literal.
      if (
        c === "'" &&
        /[0-9a-fA-F]/.test(text[i - 1] ?? '') &&
        /[0-9a-fA-F]/.test(d ?? '')
      ) {
        out += c;
        i++;
        continue;
      }
      let j = i + 1;
      while (j < n && text[j] !== c) {
        if (text[j] === '\\') j++;
        else if (text[j] === '\n' && c !== '`') break;
        j++;
      }
      out += text.slice(i, j + 1);
      i = j + 1;
    } else {
      out += c;
      i++;
    }
  }
  return out;
}

/** The text of the balanced `(` ... `)` that starts at `open`, without the outer parentheses. */
function balanced(text: string, open: number): string {
  let depth = 0;
  for (let i = open; i < text.length; i++) {
    if (text[i] === '(') depth++;
    else if (text[i] === ')' && --depth === 0) return text.slice(open + 1, i);
  }
  return text.slice(open + 1);
}

const stripCache = new Map<string, string>();
const readStripped = (file: string) => {
  let text = stripCache.get(file);
  if (text === undefined) {
    text = stripComments(read(file));
    stripCache.set(file, text);
  }
  return text;
};

interface Table {
  file: string;
  entries: Record<string, string>;
}

const tables = new Map<string, Table>();
const duplicateTables: string[] = [];
for (const file of tsFiles) {
  const text = stripComments(read(file));
  for (const match of text.matchAll(TABLE_RE)) {
    const entries: Record<string, string> = {};
    for (const line of match[2]!.matchAll(
      /(\w+):\s*['"]([A-Z][A-Z0-9_]*)['"]/g
    )) {
      entries[line[1]!] = line[2]!;
    }
    if (tables.has(match[1]!)) {
      duplicateTables.push(
        `${match[1]} (${tables.get(match[1]!)!.file} and ${rel(file)})`
      );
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
    stripComments(read(file))
      .replace(TABLE_RE, '')
      .replace(/^\s*(?:import|export)\b[^;]*?from\s+['"][^'"]+['"];?/gm, '')
  )
  .join('\n');

const nativeFiles = walk(
  ROOT,
  /\.(kt|java|mm|m|h|hpp|cpp|cc|swift)$/,
  /node_modules|third_party|[\\/]include[\\/]|jniLibs|[\\/]example[\\/]|[\\/]build[\\/]|[\\/]\.git|[\\/]test[\\/]|[\\/]\.cxx|prebuilt|[\\/]lib[\\/]|[\\/]src[\\/]__/
).filter((file) => /^(android|ios|cpp)[\\/]/.test(rel(file)));

/** Native literal -> files that contain it. */
const nativeLiterals = new Map<string, Set<string>>();
for (const file of nativeFiles) {
  for (const match of readStripped(file).matchAll(CODE_LITERAL_RE)) {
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
  STT_BPE_VOCAB_REQUIRED: 'message prefix inside STT_INVALID_ARGUMENT',
  STT_HOTWORDS_FILE_INVALID:
    'message prefix inside STT_INVALID_ARGUMENT / STT_CONFIG_FAILED',
  STT_HOTWORDS_UNSUPPORTED:
    'message prefix inside STT_INVALID_ARGUMENT / STT_CONFIG_FAILED',
  STT_MODEL_NOT_OFFLINE: 'message prefix inside STT_INIT_FAILED',
  STT_MODELING_UNIT_INVALID: 'message prefix inside STT_INVALID_ARGUMENT',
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
 * `<MODULE>_PROVIDER_FAILED` is built at run time: C++ `ProviderFailedCode("<MODULE>", ...)` /
 * `RunEngine("<MODULE>", ...)`, and `rejectInit(..., <MODULE>_INIT_FAILED)` (Kotlin
 * `ProviderErrors`, iOS `SherpaRejectInit`) which swaps the suffix. A literal
 * `<MODULE>_PROVIDER_FAILED` (an explicit `providerCode`) counts too. Only the modules found
 * this way can deliver the code, so a catalog entry of another module is unreachable.
 */
const PROVIDER_FAILED_SUFFIX = '_PROVIDER_FAILED';
const INIT_FAILED_SUFFIX = '_INIT_FAILED';

/** `Object.NAME` (Kotlin) and `kName` (Objective-C) -> the code literal(s) they hold. */
function collectConstValues(): Map<string, Set<string>> {
  const values = new Map<string, Set<string>>();
  const put = (key: string, value: string) => {
    const set = values.get(key) ?? new Set<string>();
    set.add(value);
    values.set(key, set);
  };
  for (const file of nativeFiles) {
    const text = readStripped(file);
    if (/\.kt$/.test(file)) {
      const objectName = /\bobject (\w+)/.exec(text)?.[1];
      for (const match of text.matchAll(
        /\bconst val (\w+)\s*=\s*"([A-Z][A-Z0-9_]*)"/g
      )) {
        put(`${rel(file)}#${match[1]}`, match[2]!);
        if (objectName) put(`${objectName}.${match[1]}`, match[2]!);
      }
    } else if (/\.(mm|m|h)$/.test(file)) {
      for (const match of text.matchAll(
        /NSString\s*\*\s*(?:const\s+)?(\w+)\s*=\s*@"([A-Z][A-Z0-9_]*)"/g
      )) {
        put(match[1]!, match[2]!);
      }
    }
  }
  return values;
}
const constValues = collectConstValues();

/** Module prefixes whose `<MODULE>_PROVIDER_FAILED` native code can build. */
function deriveProviderFailedModules(): Set<string> {
  const modules = new Set<string>();
  for (const file of nativeFiles) {
    const text = readStripped(file);
    for (const match of text.matchAll(
      /\b(?:ProviderFailedCode|RunEngine)\(\s*"([A-Z][A-Z0-9_]*)"/g
    )) {
      modules.add(match[1]!);
    }
    if (
      !/\b(?:rejectInit|rejectInitFromReport|SherpaRejectInit)\(/.test(text)
    ) {
      continue;
    }
    const initCodes = new Set<string>();
    for (const match of text.matchAll(/"([A-Z][A-Z0-9_]*_INIT_FAILED)"/g)) {
      initCodes.add(match[1]!);
    }
    for (const match of text.matchAll(/\b(\w+ErrorCodes)\.INIT_FAILED\b/g)) {
      for (const v of constValues.get(`${match[1]}.INIT_FAILED`) ?? []) {
        initCodes.add(v);
      }
    }
    for (const v of constValues.get(`${rel(file)}#INIT_FAILED`) ?? []) {
      initCodes.add(v);
    }
    for (const match of text.matchAll(/\b(k\w*Init\w*)\b/g)) {
      for (const v of constValues.get(match[1]!) ?? []) initCodes.add(v);
    }
    for (const code of initCodes) {
      if (code.endsWith(INIT_FAILED_SUFFIX)) {
        modules.add(code.slice(0, -INIT_FAILED_SUFFIX.length));
      }
    }
  }
  for (const code of nativeLiterals.keys()) {
    if (code.endsWith(PROVIDER_FAILED_SUFFIX)) {
      modules.add(code.slice(0, -PROVIDER_FAILED_SUFFIX.length));
    }
  }
  return modules;
}
const composedProviderCodes = new Set(
  [...deriveProviderFailedModules()].map(
    (module) => `${module}${PROVIDER_FAILED_SUFFIX}`
  )
);

/**
 * `SO_START_CODES("<PREFIX>")` (`LiveStartCodes.h`) builds a table of five codes per module by
 * compile-time literal concatenation (`BufAccess.h`). A module can deliver only the codes its
 * start spec can produce (`BufAccess.cpp`): a lookup or kind failure always (NOT_FOUND,
 * KIND_MISMATCH), NOT_RECORDING only when a buffer needs `Recording`, SAMPLE_RATE_MISMATCH only
 * when a buffer expects a sample rate (`sampleRates` / `expect.sampleRate` > 0) or follows
 * another buffer's rate (`rateOf`), CHANNEL_COUNT_MISMATCH only when a buffer expects a channel
 * count (`channels` / `expect.channels` > 0). Live outputs fail with NOT_FOUND only.
 */
const START_CODES_FILE = 'android/src/main/cpp/common/LiveStartCodes.h';
const START_NOT_RECORDING = '_BUFFER_NOT_RECORDING';
const START_SAMPLE_RATE = '_SAMPLE_RATE_MISMATCH';
const START_CHANNELS = '_CHANNEL_COUNT_MISMATCH';
const START_ALWAYS = ['_BUFFER_NOT_FOUND', '_BUFFER_KIND_MISMATCH'];
const START_CODE_SUFFIXES = [
  ...START_ALWAYS,
  START_NOT_RECORDING,
  START_SAMPLE_RATE,
  START_CHANNELS,
];

/**
 * The optional start codes (beyond NOT_FOUND and KIND_MISMATCH) each module's start spec can
 * produce. The test derives the same sets from the Kotlin `LiveStartSpec` / `withLiveStart`
 * and the iOS `BufSpec` and fails when a spec and this map disagree (both directions).
 */
const START_CODES_BY_MODULE: Record<string, string[]> = {
  STT: [START_NOT_RECORDING, START_SAMPLE_RATE],
  KWS: [START_NOT_RECORDING, START_SAMPLE_RATE],
  VAD: [START_NOT_RECORDING, START_SAMPLE_RATE],
  DIARIZATION: [START_NOT_RECORDING, START_SAMPLE_RATE],
  ENHANCEMENT: [START_NOT_RECORDING, START_SAMPLE_RATE],
  SEPARATION: [START_NOT_RECORDING, START_SAMPLE_RATE],
  TTS: [START_NOT_RECORDING, START_SAMPLE_RATE],
  LANGUAGE_ID: [START_NOT_RECORDING],
  AUDIO_TAGGING: [START_NOT_RECORDING],
  SPEAKER_IDENTIFICATION: [START_NOT_RECORDING],
  PUNCTUATION: [START_NOT_RECORDING],
  SEGMENTATION: [START_NOT_RECORDING],
  PCM_PLAYER: [START_CHANNELS],
};

/** StartCodesId name (`Stt`, `LanguageId`, ...) -> module prefix (`STT`, `LANGUAGE_ID`, ...). */
const startModuleOfId = new Map<string, string>();
for (const match of read(path.join(ROOT, START_CODES_FILE)).matchAll(
  /StartCodes k(\w+) = SO_START_CODES\("([A-Z_]+)"\)/g
)) {
  startModuleOfId.set(match[1]!, match[2]!);
}

/** The codes of every start table: always NOT_FOUND and KIND_MISMATCH, the map's others. */
const startCodes = [...startModuleOfId.values()].flatMap((module) =>
  [...START_ALWAYS, ...(START_CODES_BY_MODULE[module] ?? [])].map(
    (suffix) => `${module}${suffix}`
  )
);

/**
 * `SO_OFFLINE_RUN_CODES("<PREFIX>", ...)` (`OfflineRunCodes.h`) builds NOT_FOUND, KIND_MISMATCH and
 * EMPTY of an offline feature run by literal concatenation: every row delivers all three.
 */
const OFFLINE_RUN_CODES_FILE = 'android/src/main/cpp/common/OfflineRunCodes.h';
const OFFLINE_RUN_SUFFIXES = [
  '_BUFFER_NOT_FOUND',
  '_BUFFER_KIND_MISMATCH',
  '_BUFFER_EMPTY',
];
const offlineRunModules = [
  ...read(path.join(ROOT, OFFLINE_RUN_CODES_FILE)).matchAll(
    /SO_OFFLINE_RUN_CODES\("([A-Z_]+)"/g
  ),
]
  .map((match) => match[1]!)
  .filter((module) => module !== 'P');
const offlineRunCodes = offlineRunModules.flatMap((module) =>
  OFFLINE_RUN_SUFFIXES.map((suffix) => `${module}${suffix}`)
);

/** What the start specs of each module can produce, read from the Kotlin and iOS sources. */
function deriveStartCodes(): Map<string, Set<string>> {
  const derived = new Map<string, Set<string>>();
  const add = (module: string, suffix: string) => {
    const set = derived.get(module) ?? new Set<string>();
    set.add(suffix);
    derived.set(module, set);
  };
  const nonZero = (token: string | undefined) => {
    const t = (token ?? '').trim();
    return t !== '' && t !== '0';
  };
  for (const file of nativeFiles) {
    const text = readStripped(file);
    if (/\.kt$/.test(file)) {
      const modules: string[] = [];
      for (const match of text.matchAll(
        /LiveStartSpec\(\s*StartCodesId\.(\w+)/g
      )) {
        const module = startModuleOfId.get(match[1]!);
        if (!module) continue;
        modules.push(module);
        const args = balanced(text, text.indexOf('(', match.index));
        if (/LiveBufNeed\.RECORDING/.test(args))
          add(module, START_NOT_RECORDING);
        if (/\bchannels\s*=\s*(?!0\b)\w/.test(args))
          add(module, START_CHANNELS);
        if (/\brateOf\s*=\s*(?!-1\b)\d/.test(args))
          add(module, START_SAMPLE_RATE);
      }
      // `withLiveStart(spec, ids, intArrayOf(rate, ...))`: a non-zero entry is an expected rate.
      for (const match of text.matchAll(/\bwithLiveStart\(/g)) {
        const args = balanced(text, match.index + match[0].length - 1);
        const rates = /intArrayOf\(([^)]*)\)/.exec(args);
        if (rates && rates[1]!.split(',').some((entry) => nonZero(entry))) {
          for (const module of modules) add(module, START_SAMPLE_RATE);
        }
      }
    } else if (/\.(mm|m|h|hpp|cpp|cc)$/.test(file)) {
      if (file.endsWith(START_CODES_FILE)) continue;
      const modules = [
        ...text.matchAll(/so_start_codes::k(\w+)|StartCodesId::(\w+)/g),
      ]
        .map((match) => startModuleOfId.get((match[1] ?? match[2])!))
        .filter((module): module is string => !!module);
      if (modules.length === 0) continue;
      for (const module of new Set(modules)) {
        if (/\bNeed::Recording\b/.test(text)) add(module, START_NOT_RECORDING);
        if (/\.rateOf\s*=/.test(text)) add(module, START_SAMPLE_RATE);
        // `{ sampleRate, channels }` right after the Need of a positional BufSpec.
        for (const group of text.matchAll(/Need::\w+,\s*\{([^{}]*)\}/g)) {
          const [rate, channels] = group[1]!.split(',');
          if (nonZero(rate)) add(module, START_SAMPLE_RATE);
          if (nonZero(channels)) add(module, START_CHANNELS);
        }
        if (/\.expect\.sampleRate\s*=/.test(text))
          add(module, START_SAMPLE_RATE);
        if (/\.expect\.channels\s*=/.test(text)) add(module, START_CHANNELS);
      }
    }
  }
  return derived;
}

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

/**
 * Every native string literal that takes part in building a code at run time, per file: a
 * suffix (`"_PROVIDER_FAILED"`), a template (`"PROVIDER_%@_PROBE_FAILED"`, `"X_${y}"`) or a
 * prefix a passthrough recognises (`"TEXT_"`). The test finds them by shape (leading `_`,
 * `%@` / `%s` / `%d` or a Kotlin `$x` template inside a code-shaped literal, a trailing `_`) and
 * fails for one that is not registered here (and for a registered one that is gone), so a new
 * composed code cannot appear without its produced codes being accounted for:
 * - `start`: `<MODULE>` + suffix; the codes are START_CODES_BY_MODULE (derived from the specs),
 * - `offline`: `<MODULE>` + suffix of an offline-run table (`OfflineRunCodes.h`); the codes are
 *   `offlineRunCodes` (every row builds all three),
 * - `ffmpeg`: `<PREFIX>` + suffix; the codes are FFMPEG_GUARD,
 * - `provider`: `<MODULE>_PROVIDER_FAILED`; the modules are derived (ProviderFailedCode /
 *   RunEngine prefixes and the init codes that go through rejectInit),
 * - `init`: a recogniser of `*_INIT_FAILED` / `*_OUT_OF_MEMORY` (no code is built),
 * - `template`: a TEMPLATED_CODES entry,
 * - `prefix`: recognises codes of a family that native code produced elsewhere (as literals).
 */
const COMPOSING_LITERALS: Record<string, string> = {
  'android/src/main/cpp/common/OfflineRunCodes.h _BUFFER_EMPTY': 'offline',
  'android/src/main/cpp/common/OfflineRunCodes.h _BUFFER_KIND_MISMATCH':
    'offline',
  'android/src/main/cpp/common/OfflineRunCodes.h _BUFFER_NOT_FOUND': 'offline',
  'android/src/main/cpp/common/BufAccess.h _BUFFER_KIND_MISMATCH': 'start',
  'android/src/main/cpp/common/BufAccess.h _BUFFER_NOT_FOUND': 'start',
  'android/src/main/cpp/common/BufAccess.h _BUFFER_NOT_RECORDING': 'start',
  'android/src/main/cpp/common/BufAccess.h _CHANNEL_COUNT_MISMATCH': 'start',
  'android/src/main/cpp/common/BufAccess.h _SAMPLE_RATE_MISMATCH': 'start',
  'android/src/main/cpp/jni/alignment/sherpa-onnx-alignment-jni.cpp ALIGNMENT_':
    'prefix',
  'android/src/main/cpp/jni/audio/FfmpegFormatGuard.cpp _FORMAT_UNSUPPORTED':
    'ffmpeg',
  'android/src/main/cpp/jni/audio/FfmpegFormatGuard.cpp _INTERNAL_ERROR':
    'ffmpeg',
  'android/src/main/cpp/jni/audio/FfmpegFormatGuard.cpp _NOT_FOUND': 'ffmpeg',
  'android/src/main/cpp/jni/audio/FfmpegFormatGuard.cpp _OPEN_FAILED': 'ffmpeg',
  'android/src/main/cpp/jni/audio/FfmpegFormatGuard.cpp _UNSUPPORTED': 'ffmpeg',
  'android/src/main/cpp/jni/audio/audio_encode_jni.cpp ENCODE_': 'prefix',
  'android/src/main/cpp/jni/segmentbuffer/sherpa-onnx-segengine-jni.cpp SEGMENTATION_':
    'prefix',
  'android/src/main/cpp/jni/segmentbuffer/sherpa-onnx-segengine-jni.cpp SEGMENT_':
    'prefix',
  'android/src/main/cpp/jni/segmentbuffer/sherpa-onnx-segmentbuffer-jni.cpp SEGMENT_':
    'prefix',
  'android/src/main/cpp/jni/textbuffer/sherpa-onnx-textbuffer-jni.cpp TEXT_':
    'prefix',
  'android/src/main/cpp/ort/NativeRunGuard.h _PROVIDER_FAILED': 'provider',
  'android/src/main/cpp/ort/ProviderError.h _PROVIDER_FAILED': 'provider',
  'android/src/main/cpp/textbuffer/TextRegistry.cpp TEXT_': 'prefix',
  'android/src/main/cpp/video/preview/PlaybackController.cpp VIDEO_DECODE_':
    'prefix',
  'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt AUDIO_': 'prefix',
  'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt AUDIO_VISUALIZATION_':
    'prefix',
  'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt DECODE_': 'prefix',
  'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt FILEIO_': 'prefix',
  'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt IMAGE_': 'prefix',
  'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt PROBE_': 'prefix',
  'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt PROVIDER_${label}_PROBE_FAILED':
    'template',
  'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt VIDEO_': 'prefix',
  'android/src/main/java/com/sherpaonnx/assets/core/AssetPackDelivery.kt PAD_DELIVERY_${statusName(status).uppercase()}':
    'template',
  'android/src/main/java/com/sherpaonnx/errors/InitRejectionPromise.java _INIT_FAILED':
    'init',
  'android/src/main/java/com/sherpaonnx/errors/InitRejectionPromise.java _OUT_OF_MEMORY':
    'init',
  'android/src/main/java/com/sherpaonnx/errors/ProviderErrors.kt _INIT_FAILED':
    'provider',
  'android/src/main/java/com/sherpaonnx/errors/ProviderErrors.kt _PROVIDER_FAILED':
    'provider',
  'ios/SherpaOnnx.mm PROVIDER_%@_PROBE_FAILED': 'template',
  'ios/audio/bridge/SherpaOnnx+PipelineAudio.mm AUDIO_': 'prefix',
  'ios/audio/bridge/SherpaOnnx+PipelineAudio.mm AUDIO_SAVE_': 'prefix',
  'ios/audio/bridge/SherpaOnnx+PipelineAudio.mm AUDIO_VISUALIZATION_': 'prefix',
  'ios/audio/bridge/SherpaOnnx+PipelineAudio.mm DECODE_': 'prefix',
  'ios/audio/bridge/SherpaOnnx+PipelineAudio.mm FILEIO_': 'prefix',
  'ios/audio/bridge/SherpaOnnx+PipelineAudio.mm PROBE_': 'prefix',
  'ios/provider/SherpaProviderErrors.h _INIT_FAILED': 'provider',
  'ios/provider/SherpaProviderErrors.h _OUT_OF_MEMORY': 'init',
  'ios/provider/SherpaProviderErrors.h _PROVIDER_FAILED': 'provider',
  'ios/segmentbuffer/bridge/SherpaOnnx+SegmentBuffer.mm SEGMENTATION_':
    'prefix',
  'ios/segmentbuffer/bridge/SherpaOnnx+SegmentBuffer.mm SEGMENT_': 'prefix',
  'ios/textbuffer/bridge/SherpaOnnx+TextBuffer.mm TEXT_': 'prefix',
};

/** The composing literals found by shape in the (comment-free) native sources. */
function findComposingLiterals(): string[] {
  const found = new Set<string>();
  const shapes = [
    /^_[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)*$/,
    /^[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)*_?(?:%@|%s|%d|\$\{[^}]*\}|\$\w+)(?:_[A-Z0-9]+)*$/,
    /^(?:%@|%s|%d|\$\{[^}]*\}|\$\w+)(?:_[A-Z0-9]+)+$/,
    /^[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)*_$/,
  ];
  for (const file of nativeFiles) {
    for (const match of readStripped(file).matchAll(/"([^"\n]*)"/g)) {
      if (shapes.some((shape) => shape.test(match[1]!))) {
        found.add(`${rel(file)} ${match[1]}`);
      }
    }
  }
  return [...found].sort();
}

/** Catalog codes delivered by TS-only code paths that are built from templates. */
const TS_ONLY_REACHABLE: Record<string, string> = {};

/** Native code-literal files where a literal that is not a catalog value is tolerated. */
const DOC_NON_CODES = new Set<string>([...Object.keys(MESSAGE_PREFIXES)]);

/**
 * Code constants defined in Objective-C(++) / C++ / Java / Swift: `NSString *const kX = @"CODE"`,
 * `static NSString *kX = @"CODE"`, `constexpr const char* kX = "CODE"`, `const char kX[] = "CODE"`,
 * `std::string kX = "CODE"`, `static final String X = "CODE"`, `#define X "CODE"`.
 */
const NATIVE_CONST_DEF_RES = [
  /(?:NSString\s*\*\s*(?:const\s+)?|\bchar\s*(?:const\s*)?\*?\s*(?:const\s+)?|\bstd::string(?:_view)?\s+(?:const\s+)?|\bauto\s+(?:const\s+)?|\bString\s+)(\w+)\s*(?:\[\s*\])?\s*=\s*@?"([A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+)"/g,
  /#define\s+(\w+)\s+@?"([A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+)"/g,
];

/** A definition is not a use: the constants (Objective-C, C++, Java, Swift, Kotlin) nobody reads. */
function findUnusedNativeConstants(): string[] {
  const texts = nativeFiles.map((file) => ({ file, text: readStripped(file) }));
  const unused: string[] = [];
  const word = (name: string) => new RegExp(`\\b${name}\\b`, 'g');
  const count = (text: string, name: string) =>
    (text.match(word(name)) ?? []).length;
  type Def = { file: string; name: string; code: string };
  const defs: Def[] = [];
  for (const { file, text } of texts) {
    if (/\.kt$/.test(file)) {
      if (/ErrorCodes\.kt$/.test(file)) continue; // qualified-use check below
      for (const match of text.matchAll(
        /\bconst val (\w+)\s*=\s*"([A-Z][A-Z0-9_]*)"/g
      )) {
        defs.push({ file, name: match[1]!, code: match[2]! });
      }
      continue;
    }
    for (const re of NATIVE_CONST_DEF_RES) {
      for (const match of text.matchAll(re)) {
        defs.push({ file, name: match[1]!, code: match[2]! });
      }
    }
  }
  const defsPerName = new Map<string, number>();
  for (const { name } of defs) {
    defsPerName.set(name, (defsPerName.get(name) ?? 0) + 1);
  }
  for (const { file, name, code } of defs) {
    // A header constant, or one a header declares `extern`, is used from any file.
    const header =
      /\.(h|hpp)$/.test(file) ||
      texts.some((t) =>
        new RegExp(`\\bextern\\s+[^;]*\\b${name}\\b`).test(t.text)
      );
    const kotlinOrJava = /\.(kt|java)$/.test(file);
    // A header constant is used from any file; any other one inside its own file (Kotlin and
    // Java constants of other files count too: they are public API of the object).
    const scope = header
      ? texts.map((t) => t.text)
      : kotlinOrJava
      ? texts.filter((t) => /\.(kt|java)$/.test(t.file)).map((t) => t.text)
      : [texts.find((t) => t.file === file)!.text];
    const total = scope.reduce((n, text) => n + count(text, name), 0);
    const definitions = header || kotlinOrJava ? defsPerName.get(name)! : 1;
    // Same-file redefinitions of one name (a local per function) count as definitions.
    const sameFile = defs.filter(
      (d) => d.file === file && d.name === name
    ).length;
    const own = header || kotlinOrJava ? definitions : sameFile;
    if (total - own <= 0) unused.push(`${rel(file)}: ${name} = "${code}"`);
  }
  return [...new Set(unused)].sort();
}

// ---------------------------------------------------------------------------------------------
// Checks
// ---------------------------------------------------------------------------------------------

/** `Table.MEMBER` references that deliver a code: a comparison (`=== X.Y`, `case X.Y`) does not. */
function memberDelivers(ref: string): boolean {
  const escaped = ref.replace('.', '\\.');
  const comparison = new RegExp(
    `(?:[!=]==?\\s*|\\bcase\\s+)${escaped}\\b|\\b${escaped}\\s*[!=]==?`
  );
  const all = [...tsCodeText.matchAll(new RegExp(`\\b${escaped}\\b`, 'g'))];
  const compared = [...tsCodeText.matchAll(new RegExp(comparison, 'g'))];
  return all.length > compared.length;
}

describe('error code catalog', () => {
  it('finds the catalog tables', () => {
    expect(tables.size).toBeGreaterThan(40);
    expect(catalog.size).toBeGreaterThan(500);
  });

  it('declares every table name once', () => {
    expect(duplicateTables).toEqual([]);
  });

  it('keeps every table entry unique per table', () => {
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
    const bufAccess = read(
      path.join(ROOT, 'android/src/main/cpp/common/BufAccess.h')
    );
    for (const suffix of START_CODE_SUFFIXES) {
      if (!bufAccess.includes(`"${suffix}"`))
        stale.push(`start code suffix ${suffix}`);
    }
    const offlineRunHeader = read(path.join(ROOT, OFFLINE_RUN_CODES_FILE));
    for (const suffix of OFFLINE_RUN_SUFFIXES) {
      if (!offlineRunHeader.includes(`"${suffix}`))
        stale.push(`offline run code suffix ${suffix}`);
    }
    if (offlineRunModules.length < 9)
      stale.push('too few SO_OFFLINE_RUN_CODES modules found');
    if (startCodes.length < 30)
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

  it('keeps the internal video codes internal', () => {
    // VIDEO_TRY_AGAIN never reaches a caller: a binder that stays busy is a GPU that does not
    // finish, and every site that gives up after its retries maps it to VIDEO_GPU_UNAVAILABLE
    // (the preview drops the frame of a layer instead; its loop treats TRY_AGAIN as a drop).
    const cpp = (file: string) => read(path.join(ROOT, file));
    const exportSource = cpp(
      'android/src/main/cpp/video/encode/GpuExportVideo.cpp'
    );
    expect(exportSource).toMatch(
      /kErrTryAgain\s*\?\s*Status::Fail\(kErrGpuUnavailable/
    );
    const previewSource = cpp(
      'android/src/main/cpp/video/preview/CompositorRenderer.cpp'
    );
    expect(previewSource).toMatch(
      /b\.status\.errorCode == kErrTryAgain\)\s*\{\s*return Status::Fail\(kErrGpuUnavailable/
    );
    expect(cpp('android/src/main/cpp/video/compose/StillReadback.cpp')).toMatch(
      /return Status::Fail\(kErrGpuUnavailable/
    );
  });

  it('knows every literal that builds a code at run time', () => {
    const found = findComposingLiterals();
    expect(found.filter((entry) => !(entry in COMPOSING_LITERALS))).toEqual([]);
    expect(
      Object.keys(COMPOSING_LITERALS).filter((entry) => !found.includes(entry))
    ).toEqual([]);
    // Every template of the registry has its produced codes in TEMPLATED_CODES.
    const templates = Object.entries(COMPOSING_LITERALS)
      .filter(([, kind]) => kind === 'template')
      .map(([entry]) => entry)
      .sort();
    expect(
      TEMPLATED_CODES.map(({ file, template }) => `${file} ${template}`).sort()
    ).toEqual(templates);
  });

  it('lists the codes the native code composes at run time', () => {
    const missing: string[] = [];
    for (const { codes } of TEMPLATED_CODES) {
      for (const code of codes) if (!catalog.has(code)) missing.push(code);
    }
    for (const code of startCodes) {
      if (!catalog.has(code)) missing.push(code);
    }
    for (const code of offlineRunCodes) {
      if (!catalog.has(code)) missing.push(code);
    }
    for (const prefix of FFMPEG_GUARD.prefixes) {
      for (const suffix of FFMPEG_GUARD.suffixes) {
        const code = `${prefix}_${suffix}`;
        if (!catalog.has(code)) missing.push(code);
      }
    }
    for (const code of composedProviderCodes) {
      if (!catalog.has(code)) missing.push(code);
    }
    expect(missing).toEqual([]);
  });

  it('derives the start codes of every module from its start specs', () => {
    const derived = deriveStartCodes();
    const diff: string[] = [];
    for (const module of startModuleOfId.values()) {
      const expected = [...(START_CODES_BY_MODULE[module] ?? [])].sort();
      const actual = [...(derived.get(module) ?? [])].sort();
      if (expected.join() !== actual.join()) {
        diff.push(
          `${module}: map ${JSON.stringify(
            expected
          )} but the specs produce ${JSON.stringify(actual)}`
        );
      }
    }
    for (const module of Object.keys(START_CODES_BY_MODULE)) {
      if (![...startModuleOfId.values()].includes(module)) {
        diff.push(`${module} is in the map but has no start table`);
      }
    }
    expect(diff).toEqual([]);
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
        if (offlineRunCodes.includes(code)) return false;
        if (TEMPLATED_CODES.some(({ codes }) => codes.includes(code))) {
          return false;
        }
        if (composedProviderCodes.has(code)) return false;
        const ref = memberRefs.get(code);
        // A table member (`SttErrorCode.DESTROYED`) that TS code outside its table delivers
        // (throws, rejects, returns); a comparison only reads the code.
        if (ref && memberDelivers(ref)) return false;
        return true;
      })
      .sort();
    expect(unreachable).toEqual([]);
  });

  it('has no <MODULE>_PROVIDER_FAILED in the catalog that no module can build', () => {
    const orphan = [...catalog].filter(
      (code) =>
        code.endsWith(PROVIDER_FAILED_SUFFIX) &&
        !composedProviderCodes.has(code) &&
        !code.startsWith('PROVIDER_')
    );
    expect(orphan).toEqual([]);
  });

  it('has no unused code constant (a definition is not a use)', () => {
    const kotlin = walk(
      path.join(ROOT, 'android', 'src', 'main', 'java'),
      /\.kt$/,
      /node_modules/
    );
    const allKotlin = kotlin.map((file) => ({
      file,
      text: stripComments(read(file)),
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
    expect([...unused.sort(), ...findUnusedNativeConstants()]).toEqual([]);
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

/**
 * Tables whose codes a doc lists although the table is not mapped to it above: the doc's own
 * calls can reject with them (EXTRA_TABLE_REASONS says why, per table).
 */
const EXTRA_TABLE_REASONS: Record<string, string> = {
  DOWNLOAD_ERROR_CODES:
    'the extraction runs inside a model download and rejects with the download codes',
  DecodeErrorCode:
    'the streaming decode of an audio file rejects with the decode codes',
  EnhancementErrorCode:
    'the engine takes the enhancement segmentation option and rejects with its code',
  OrchestrationErrorCode:
    'the offline call runs through the orchestration layer, which rejects a cancelled run',
  PipelineAudioErrorCode:
    'the call reads or writes an audio buffer, so a buffer failure of the audio registry reaches it',
  PipelineErrorCode:
    'a pipeline start or control call rejects with the shared pipeline codes',
  PipelineSegmentErrorCode:
    'the call reads or writes a segment buffer, so a failure of the segment registry reaches it',
  PipelineTextErrorCode:
    'the call writes a text buffer, so a failure of the text registry reaches it',
  ProviderErrorCode:
    'the call takes a `provider` option, and an invalid request rejects before any engine work',
  SegmentLinkErrorCode:
    'the engine links segments with a link map and rejects with the link codes',
  SegmentationErrorCode:
    'the live overload attaches the segmentation engine to the input first and rejects with its start codes',
  VideoBufferErrorCode:
    'the call runs inside a video export or preview and rejects with the video buffer codes',
  VideoPreviewErrorCode:
    'the call works with a video preview and rejects with the preview codes',
};

const DOC_EXTRA_TABLES: Record<string, string[]> = {
  'alignment-offline.md': [
    'OrchestrationErrorCode',
    'PipelineSegmentErrorCode',
    'ProviderErrorCode',
  ],
  'audio-tagging-live.md': [
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'SegmentationErrorCode',
  ],
  'audio-tagging-offline.md': ['OrchestrationErrorCode', 'ProviderErrorCode'],
  'audio-visualization.md': ['PipelineAudioErrorCode'],
  'audiobuffer-offline.md': ['OrchestrationErrorCode'],
  'audiobuffer-streaming.md': ['DecodeErrorCode'],
  'audiomix.md': ['VideoBufferErrorCode', 'VideoPreviewErrorCode'],
  'diarization-offline.md': ['PipelineSegmentErrorCode', 'ProviderErrorCode'],
  'diarization-streaming.md': ['PipelineAudioErrorCode', 'ProviderErrorCode'],
  'enhancement-offline.md': [
    'OrchestrationErrorCode',
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'ProviderErrorCode',
    'SegmentationErrorCode',
  ],
  'enhancement-streaming.md': [
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'ProviderErrorCode',
  ],
  'extraction.md': ['DOWNLOAD_ERROR_CODES'],
  'kws-streaming.md': [
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'ProviderErrorCode',
  ],
  'language-identification-live.md': [
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'SegmentationErrorCode',
  ],
  'language-identification-offline.md': [
    'OrchestrationErrorCode',
    'PipelineSegmentErrorCode',
    'ProviderErrorCode',
  ],
  'ocr-offline.md': ['ProviderErrorCode'],
  'pcm-player.md': ['PipelineAudioErrorCode'],
  'punctuation-offline.md': [
    'OrchestrationErrorCode',
    'PipelineErrorCode',
    'PipelineTextErrorCode',
    'ProviderErrorCode',
    'SegmentationErrorCode',
  ],
  'punctuation-streaming.md': ['PipelineErrorCode', 'ProviderErrorCode'],
  'segmentation-engine.md': [
    'EnhancementErrorCode',
    'PipelineAudioErrorCode',
    'PipelineSegmentErrorCode',
    'SegmentLinkErrorCode',
  ],
  'separation-live.md': [
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'SegmentationErrorCode',
  ],
  'separation-offline.md': ['OrchestrationErrorCode', 'ProviderErrorCode'],
  'speaker-identification-live.md': [
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'SegmentationErrorCode',
  ],
  'speaker-identification-offline.md': [
    'OrchestrationErrorCode',
    'PipelineAudioErrorCode',
    'PipelineSegmentErrorCode',
    'ProviderErrorCode',
  ],
  'stt-offline.md': [
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'PipelineTextErrorCode',
    'ProviderErrorCode',
    'SegmentationErrorCode',
  ],
  'stt-streaming.md': [
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'ProviderErrorCode',
  ],
  'tts-live.md': [
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'SegmentationErrorCode',
  ],
  'tts-offline.md': ['ProviderErrorCode'],
  'vad-streaming.md': [
    'OrchestrationErrorCode',
    'PipelineAudioErrorCode',
    'PipelineErrorCode',
    'PipelineSegmentErrorCode',
    'ProviderErrorCode',
  ],
  'videobuffer-offline.md': ['VideoPreviewErrorCode'],
  'videopreview.md': ['VideoBufferErrorCode'],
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

  it('lists only the codes of its own module tables in a doc error table', () => {
    const own = new Map<string, Set<string>>();
    const addTo = (doc: string, table: string) => {
      const set = own.get(doc) ?? new Set<string>();
      for (const code of Object.values(tables.get(table)?.entries ?? {})) {
        set.add(code);
      }
      own.set(doc, set);
    };
    for (const [table, docs] of Object.entries(TABLE_DOCS)) {
      for (const doc of docs) addTo(doc, table);
    }
    for (const [doc, extra] of Object.entries(DOC_EXTRA_TABLES)) {
      for (const table of extra) addTo(doc, table);
    }
    const foreign: string[] = [];
    for (const [doc, codes] of docRows) {
      for (const code of codes) {
        if (DOC_NON_CODES.has(code)) continue;
        if (!own.get(doc)?.has(code)) foreign.push(`${doc}: ${code}`);
      }
    }
    expect(foreign.sort()).toEqual([]);
  });

  it('keeps the extra doc tables honest', () => {
    const stale: string[] = [];
    for (const [doc, extra] of Object.entries(DOC_EXTRA_TABLES)) {
      for (const table of extra) {
        if (!tables.has(table)) stale.push(`${doc}: unknown table ${table}`);
        if (!EXTRA_TABLE_REASONS[table])
          stale.push(`${doc}: ${table} has no reason`);
        if (TABLE_DOCS[table]?.includes(doc)) {
          stale.push(`${doc}: ${table} is already mapped`);
        }
        if (!docRows.has(doc)) stale.push(`${doc}: unknown doc`);
      }
    }
    expect(stale).toEqual([]);
  });

  it('has one Error codes section per doc', () => {
    const duplicated = docFiles
      .map((file) => ({
        doc: path.basename(file),
        count: (read(file).match(/^## Error codes\s*$/gm) ?? []).length,
      }))
      .filter(({ count }) => count > 1)
      .map(({ doc, count }) => `${doc}: ${count}`);
    expect(duplicated).toEqual([]);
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
