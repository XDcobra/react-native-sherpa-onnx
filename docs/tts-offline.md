# Offline Text-to-Speech (TTS)

## Introduction

On-device **batch** synthesis with a **pipeline-first** API. Supports VITS, Matcha, Kokoro, Kitten, Pocket, Zipvoice, and Supertonic model families with optional voice cloning (Zipvoice / Pocket). For live synthesis with PCM playback (offline weights on live buffers), see [tts-live.md](tts-live.md).

Import path: **`react-native-sherpa-onnx/tts`**.

Buffer helpers: `react-native-sherpa-onnx/audiobuffer`, `react-native-sherpa-onnx/textbuffer`, `react-native-sherpa-onnx/audio`.

## Quick start

All buffer parameters accept refs directly. Prefer refs over raw string ids. If you pass raw ids, malformed values are rejected early with `AUDIO_INVALID_ARGUMENT` or `TEXT_INVALID_ARGUMENT`.

### 1) Synthesize and save to WAV

```ts
import { createTts, detectTtsModel } from 'react-native-sherpa-onnx/tts';
import { createOfflineTextBufferFromText, releasePipelineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';
import {
  createEmptyOfflineAudioBuffer,
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

const modelPath = { kind: 'app', base: 'apkAsset', path: 'models/vits-piper-en_US-lessac-medium' };

// Detect without loading the engine — cheap pre-check that gives you `modelType` and model info.
const det = await detectTtsModel({ kind: 'app', base: 'apkAsset', path: 'models/vits-piper-en_US-lessac-medium' });
if (!det.success || det.modelType !== 'vits') throw new Error(det.error ?? 'Expected VITS model');

// Create engine. Explicit modelType required when you want modelOptions.
const tts = await createTts({
  modelSource: modelPath,
  modelType: 'vits',
  numThreads: 2,
  modelOptions: { vits: { noiseScale: 0.667, noiseScaleW: 0.8, lengthScale: 1.0 } },
});

// Step 1: get model sample rate (audioOut must match exactly)
const sr = await tts.getSampleRate(); // e.g. 22050

// Step 2: allocate buffers
const textBuf = await createOfflineTextBufferFromText('Hello, world.');
const audioBuf = await createEmptyOfflineAudioBuffer(sr); // empty output target

// Step 3: synthesize (buffer-to-buffer, no JS round-trip)
await tts.synthesize(textBuf, audioBuf, { sid: 0, speed: 1.0 });

// Step 4: inspect result
const info = await getPipelineAudioBufferInfo(audioBuf);
console.log(info.numSamples, info.sampleRate); // e.g. 44100, 22050

// Step 5: save to WAV
await saveAudioAsFile(audioBuf, { kind: 'fs', path: '/path/to/output.wav' }, 'wav');

// Step 6: release buffers (free native memory)
await releasePipelineTextBuffer(textBuf);
await releasePipelineAudioBuffer(audioBuf);

await tts.destroy();
```

### 2) Voice cloning (Zipvoice / Pocket)

```ts
import { createOfflineAudioBufferFromFile } from 'react-native-sherpa-onnx/audiobuffer';

// Load reference audio into a buffer first
const refAudio = await createOfflineAudioBufferFromFile({
  kind: 'fs',
  path: '/path/to/reference.wav',
});

const textBuf = await createOfflineTextBufferFromText('Clone this voice.');
const audioBuf = await createEmptyOfflineAudioBuffer(sr);

await tts.synthesize(textBuf, audioBuf, {
  voiceClone: {
    kind: 'zipvoice',
    referenceAudio: refAudio, // OfflineAudioBufferRef — not raw samples
    referenceText: 'Transcript of the reference recording.', // required for Zipvoice
  },
  // silenceScale applies on every path; numSteps also applies with Zipvoice/Pocket cloning
  silenceScale: 0.2,
  numSteps: 5,
});

await releasePipelineAudioBuffer(refAudio);
await releasePipelineTextBuffer(textBuf);
// keep audioBuf until you've saved/played it, then release
```

**ZipVoice lexicons.** ZipVoice reads text only through its lexicons and skips every word that is in none of them, without an error. The distilled zh-en packs ship a Chinese `lexicon.txt` only, so English text and English reference transcripts need an English lexicon too, or the output is short and unintelligible. Download `lexicon-en-us.txt` and pass both lexicons at init: `lexicon: [zhLexicon, enLexicon]` (see [Lexicons](#lexicons)).

### 2b) Supertonic `numSteps` without voice cloning

```ts
import { supportsNumSteps } from 'react-native-sherpa-onnx/tts';

// Diffusion steps without reference audio (batch or live)
if (supportsNumSteps('supertonic')) {
  await tts.synthesize(textBuf, audioBuf, { sid: 0, numSteps: 8 });
}
```

Zipvoice/Pocket require `voiceClone` when `numSteps` is set (`TTS_NUM_STEPS_REQUIRES_VOICE_CLONE` otherwise). Unsupported models throw `TTS_NUM_STEPS_UNSUPPORTED`.

### 3) Multi-speaker model

```ts
// Get speaker count from model info
const { numSpeakers } = await tts.getModelInfo(); // e.g. { sampleRate: 22050, numSpeakers: 8 }

const textBuf = await createOfflineTextBufferFromText('Speaker two here.');
const audioBuf = await createEmptyOfflineAudioBuffer(22050);

await tts.synthesize(textBuf, audioBuf, { sid: 2, speed: 1.0 }); // sid 0..numSpeakers-1

await releasePipelineTextBuffer(textBuf);
// save / play audioBuf, then:
await releasePipelineAudioBuffer(audioBuf);
```

### 4) Buffer lifecycle & cleanup pattern

```ts
// Always release what you allocate.
// Best practice: try/finally to avoid leaks on error.

const textBuf = await createOfflineTextBufferFromText(inputText);
const audioBuf = await createEmptyOfflineAudioBuffer(modelSampleRate);
try {
  await tts.synthesize(textBuf, audioBuf);
  await saveAudioAsFile(audioBuf, { kind: 'fs', path: outputPath }, 'wav');
} finally {
  await releasePipelineTextBuffer(textBuf).catch(() => {});
  await releasePipelineAudioBuffer(audioBuf).catch(() => {});
}
```

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Text in** | [`OfflineTextBuffer`](textbuffer-offline.md) | Populated text buffer |
| **Audio out** | [`OfflineAudioBuffer`](audiobuffer-offline.md) | Empty buffer at model sample rate; synthesis fills it once |
| **Engine** | `TtsEngine` via `createTts` | `synthesize`, `updateParams`, `getModelInfo`, `getSampleRate`, `getNumSpeakers`, `destroy` |

## Segmentation (Optional)

Long text in one `synthesize` call can exhaust device RAM. Auto mode splits the text buffer into chunks, synthesizes each offline, and stitches PCM in order — lower peak RAM with a small quality tradeoff at boundaries.

**Modes:** `'off'` (default — whole text in one pass) | `'auto'` (policy-driven chunks). `'manual'` is not supported.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `text_synthetic_auto` | ✅ **Default** | Sentence / length splits; `maxLengthChars` default 500 |
| `text_punctuation_assisted` | ✅ | Needs `policy.punctuationInstanceId`; then same split as synthetic |
| Speech / frame evaluators | ❌ | Audio-domain policies are not used for offline TTS |

```ts
await tts.synthesize(textBuf, audioBuf, {
  segmentation: {
    mode: 'auto',
    // policy defaults to text_synthetic_auto + maxLengthChars: 500
  },
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Live path: [tts-live.md](tts-live.md#segmentation-mandatory).

With segmentation on, a failing segment does not reject the call: the result has `status: 'failed'` (or `'partial'` / a skipped segment, per `errorRecovery`). `failedSegment.error` holds the message and `failedSegment.code` the native code (for example `TTS_OUT_OF_MEMORY` or `TTS_EMPTY_OUTPUT`, see [Error codes](#error-codes)); `skippedSegments[i].code` works the same way.

### Cancel

Pass an `AbortSignal` as `signal`. It is checked before the call starts and before each segment and retry. A segment that is already running in native code stops at the model's next chunk boundary, with `segmentation.mode: 'off'` too: ZipVoice after its current flow-matching step (one of `numSteps` per group of up to 20 words), Pocket and most other models after a sentence. Those models cannot stop inside a sentence, so a long sentence still runs to its end first. ZipVoice also reports progress after each step, so `onProgress` moves inside a sentence. On abort the promise rejects with an error whose `name` is `'AbortError'` and `code` is `'TTS_CANCELLED'`, the SDK releases its temporary buffers and `audioOut` stays empty. Currently, if the signal aborts while the last segment runs, the call still resolves.

```ts
const controller = new AbortController();
const run = tts.synthesize(textBuf, audioBuf, {
  segmentation: { mode: 'auto' },
  signal: controller.signal,
});
// elsewhere: controller.abort();
```

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `vits` | `ttsModel`, `tokens` | `ttsModel`, `tokens` (+ optional `lexicon`, one `FileSource`) |
| `matcha` | `acousticModel`, `vocoder`, `tokens` | `acousticModel`, `vocoder`, `tokens` (+ optional `lexicon`, one `FileSource` or an array) |
| `kokoro`, `kitten` | `ttsModel`, `tokens`, `voices` | same as required (+ optional `lexicon`, one `FileSource` or an array) |
| `pocket` | `lmFlow`, `lmMain`, `encoder`, `decoder`, `textConditioner`, `vocabJson`, `tokenScoresJson` | same as required |
| `zipvoice` | `encoder`, `decoder`, `vocoder`, `tokens` | same as required (+ optional `lexicon`, one `FileSource` or an array; all are loaded) |
| `supertonic` | `durationPredictor`, `textEncoder`, `vectorEstimator`, `vocoder`, `ttsJson`, `unicodeIndexer`, `voiceStyle` | same as required |

### Lexicons

VITS/Piper, Mimic3, Matcha, Kokoro, Kitten and ZipVoice turn words into tokens only through lexicon files (upstream removed espeak-ng). A word that is in none of the loaded lexicons is skipped without an error; without any lexicon and without `phonemeCodepoints` / `tokens` at synthesize time, init succeeds and raw text is rejected (`TTS_LEXICON_MISSING`, see `acceptsText`). Pocket and Supertonic have no lexicon. `espeak-ng-data` is ignored.

**`acceptsText`.** `createTts` never fails because a lexicon is missing. The engine reports whether it can turn plain text into tokens as `tts.acceptsText`. While it is `false`, `synthesize` rejects plain text (batch, streaming and live pipeline) with `TTS_LEXICON_MISSING` instead of returning empty audio; input given as `tokens` / `phonemeCodepoints` still works. In development builds (`__DEV__`) `createTts` logs a warning once per model folder when `acceptsText` is `false`. The value is decided once at init:

`acceptsText` = a lexicon is loaded (the `lexicon` option, or one detected in the model folder) **or** the engine is Pocket or Supertonic **or** the engine is VITS and the model's ONNX metadata has `frontend = "characters"`.

| Engine | Plain text without a lexicon | Why |
|---|---|---|
| VITS / Piper, Mimic3, Coqui, icefall, inflect, Melo, jieba/g2pw | `false` | Upstream builds a lexicon frontend and needs the lexicon file; Melo drops every word without one, jieba/g2pw exits on an empty one |
| VITS with metadata `frontend = "characters"` | `true` | Upstream uses its character frontend, which needs no lexicon |
| Matcha | `false` | Text goes only through the lexicon |
| Kokoro | `false` | Text goes only through the lexicon |
| Kitten | `false` | Text goes only through the lexicon |
| ZipVoice | `false` | Text goes only through the lexicons |
| Pocket | `true` | Phonemizes internally from its own vocabulary files |
| Supertonic | `true` | Phonemizes internally (unicode indexer) |

With a lexicon, every engine above reports `true`. `true` only says that a lexicon is loaded: it does not say that the lexicon fits the language of the text. Words missing from it are still skipped, and a text with no known word ends in `TTS_EMPTY_OUTPUT`.

The `frontend` key is read from the model file itself, only for a VITS model without a lexicon, straight from the protobuf header (no ONNX Runtime session, no weights loaded; a few KB read whatever the model size). If the file cannot be read, the model counts as having no character frontend and `acceptsText` is `false`. Models are read from plain files on disk.

**What the SDK does.** It lists the lexicons a source publishes and downloads one into a folder shared by all models ([Lexicons in the download manager](download-manager.md#lexicons)), and it loads the lexicon you pass at init. It does not decide which model needs which lexicon, and it never downloads one by itself.

**What your app does.** Choose the lexicon for a model (for example by language), download it when needed, pass it at init, and delete it only when no model uses it any more.

```ts
const { path } = await downloadLexicon('lexicon-vi.txt');
const tts = await createTts({
  modelSource: { kind: 'fs', path: modelDir },
  lexicon: { kind: 'fs', path },
});
```

- **Init option `lexicon`** (auto init): one `FileSource` or an array, from anywhere. It works for catalog, downloaded, bundled and custom models alike and **replaces** the lexicon files found in the model folder. Arrays are accepted for `matcha`, `kokoro`, `kitten` and `zipvoice` (all are loaded); `vits` takes one; `pocket` and `supertonic` reject it. Violations throw `TTS_INVALID_ARGUMENT`. It cannot be combined with `lexiconLanguageId`. With `initMode: 'custom'` use `customConfig.lexicon`.
- **Lexicons inside the pack** (`lexicon.txt`, `lexicon-*.txt` in the model folder) are detected without any option: `detectTtsModel` fills `lexiconLanguages`, `createTts` loads the first one (`lexicon.txt` first), ZipVoice loads all of them. `lexiconLanguageId` picks one of them.
- Changing the lexicon needs a new `createTts()`.
- Piper packs for other languages than the lexicon's: `lexicon-en-us.txt` gives every voice US pronunciations, so an `en_GB` voice reads them too.

Validate category: **`tts`**. Overview: [README — TTS](../README.md#supported-model-types) · detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Tts`).

```ts
import { createTts } from 'react-native-sherpa-onnx/tts';

const tts = await createTts({
  initMode: 'custom',
  modelType: 'vits',
  customConfig: {
    ttsModel: { kind: 'fs', path: '/data/models/model.onnx' },
    tokens: { kind: 'fs', path: '/data/models/tokens.txt' },
    lexicon: { kind: 'fs', path: '/data/models/lexicon.txt' },
  },
  modelOptions: { vits: { noiseScale: 0.667, noiseScaleW: 0.8, lengthScale: 1.0 } },
});
```

## TTS language support

### `getTtsLanguageSupport(modelType, detection?)`

```ts
function getTtsLanguageSupport(
  modelType: string | undefined,
  detection?: { lexiconLanguages?: readonly TtsLexiconLanguage[] }
): TtsLanguageSupport;
```

```ts
const support = getTtsLanguageSupport(detected.modelType, detected);
const showSynthesisLanguage = support.mechanisms.includes('synthesisLang');
```

Use the detected model and its lexicon entries to decide which language controls to show. `'lexiconReinit'` means a choice from `support.lexiconLanguages` can be passed as `lexiconLanguageId` to `createTts`. `'synthesisLang'` means the family honors `synthesize({ lang })`. Both may apply, and the synthesis option uses the lexicon already loaded at init. For catalog hints by model key, see [Model languages](model-languages.md#tts-alignment-and-ocr-hint-helpers).

- `TtsLanguageSupport` holds the available mechanisms and the detected `lexiconLanguages`.
- `TtsLanguageMechanism` is `'lexiconReinit' | 'synthesisLang'`.

## API reference

### `detectTtsModel(source, options?)`

File-based detection **without** initializing the engine. Use before `createTts` to get `modelType` and init the right `modelOptions`. Unified cross-feature detection: [model-detect.md](model-detect.md).

For `FileSource` resolution problems, this promise can reject with `FILEIO_*` errors before native model detection runs.

```ts
function detectTtsModel(
  source: FileSource,
  options?: { modelType?: TtsModelType; quantization?: QuantizationPreference }
): Promise<TtsDetectModelResult>
```

```ts
const det = await detectTtsModel({ kind: 'fs', path: '/absolute/path/to/kokoro' });
if (!det.success) throw new Error(det.error ?? 'TTS detection failed');
```

The result always includes `success`, `isStreaming: true` and `detectedModels`.
Each detected model has `type` and `modelDir`. An empty list is valid.
The streaming flag describes TTS audio output, even when detection fails.
Check `success` before using the result and read `error` for a failure message.

When available, the result also includes `modelType`, `paths`, `detectionSources`,
`quantization`, `sizeTier`, `languages` and `numSpeakers`. The optional
`lexiconLanguages` list contains `{ id, path }` entries for lexicon files.
An empty path map or lexicon list is omitted.

**Voice count before loading.** `det.numSpeakers` is the number of voices (speaker ids `0 .. numSpeakers - 1`), read from the model files without loading the engine, so a picker can show "voice n of N" before `createTts`. It is the same value `tts.getNumSpeakers()` returns later; `0` or `1` means one voice.

| Model type | Source of `numSpeakers` |
| --- | --- |
| `vits`, `kokoro`, `kitten` | `n_speakers` metadata of the model `.onnx` |
| `matcha` | `n_speakers` metadata of the acoustic model `.onnx` |
| `supertonic` | header of `voice.bin` |
| `zipvoice`, `pocket` | omitted: the voice is cloned from reference audio, there are no speaker ids |

It is also omitted for name-only detection (no model folder on disk) and when the files cannot be read.

### `createTts(options)`

```ts
function createTts(options: TtsInitializeOptions | FileSource): Promise<TtsEngine>
```

```ts
// With explicit modelType (required for modelOptions):
const tts = await createTts({
  modelSource: { kind: 'fs', path: '/models/vits-piper-en' },
  modelType: 'vits',
  numThreads: 2,
  modelOptions: { vits: { noiseScale: 0.667 } },
});

// With auto-detect (no modelOptions available):
const tts = await createTts({ kind: 'app', base: 'apkAsset', path: 'models/vits-piper-en' });

// With an explicit lexicon (replaces the lexicon files of the model folder):
const tts = await createTts({
  modelSource: { kind: 'fs', path: '/models/vits-piper-vi' },
  lexicon: { kind: 'fs', path: lexiconPath },
});
```

`lexicon` takes one `FileSource` or an array and applies to every model type that has a lexicon; see [Lexicons](#lexicons). Throws `TTS_INVALID_ARGUMENT` when it does not fit the model type.

The shared native code (one C++ resolve for Android and iOS) applies every default and range rule; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `numThreads` | whole number, default 2 (below 1 = default); Zipvoice always runs with 1 |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |
| `maxNumSentences` | whole number, default 1 (below 1 = default) |
| `silenceScale` | number from 0.01 to 10, default 0.2 |
| `noiseScale` | number ≥ 0, default 0.667 (vits, matcha) |
| `noiseScaleW` | number ≥ 0, default 0.8 (vits) |
| `lengthScale` | number > 0, default 1.0 (vits, matcha, kokoro, kitten) |

An option value that is not usable rejects with `TTS_INVALID_ARGUMENT` naming the option, before any model file is read and before a running engine of the same instance is touched: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, a negative noise scale, a `silenceScale` outside 0.01 to 10, a `lengthScale` of 0 or below, a value of the wrong type, an unknown `modelType`, a custom init without a concrete `modelType`, missing custom `modelPaths` keys, `lexicon` together with `lexiconLanguageId` (or for a model type that cannot take it), a `lexiconLanguageId` the model folder does not hold, and an `initMode` other than `'auto'` / `'custom'`. With `initMode: 'auto'`, `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `TTS_INIT_FAILED`, `TTS_PROVIDER_FAILED` or `TTS_OUT_OF_MEMORY`.

**Rule files.** `ruleFsts` and `ruleFars` (text-normalization resources) take a `FileSource` or a list of them (a list is joined with `,` for the engine); a plain string path rejects with `TTS_INVALID_ARGUMENT` naming the option, before any model file is read.

**Generation options** (`synthesize` and the live overload) follow the same native rules: `speed` > 0, `silenceScale` from 0.01 to 10 (it applies on every path; a call without it runs with the init level of the engine), `numSteps` ≥ 1 and `sid` a whole number (the model decides whether the speaker exists); a value outside its range or of the wrong type rejects with `TTS_INVALID_ARGUMENT` naming the option, before any synthesis. Boolean values of `extra` reach the model as `1` / `0`, numbers as their shortest text.

**ZipVoice without a vocoder.** A distill pack (encoder and decoder, no vocoder) is not supported; the message says so and names the fix. With `initMode: 'auto'` it rejects with `TTS_INIT_FAILED`; a custom init with encoder and decoder but no vocoder rejects with `TTS_INVALID_ARGUMENT`.

Zipvoice initialization checks for 800 MiB of available memory when the platform reports a budget. On iOS this uses the current app process limit. A lower budget rejects with `TTS_OUT_OF_MEMORY`.

**Lexicons.** The native code only offers mechanisms: the lexicon files found in the model folder (`lexiconLanguageId` picks one; Zipvoice loads every file it finds), or the explicit `lexicon` you pass. Which language maps to which lexicon file, and where it comes from, is the app's decision. `tts.acceptsText` follows one native rule: a lexicon is loaded, or the model is Pocket / Supertonic, or a VITS model declares a character frontend.

**Re-creating an instance.** Creating an engine again under an instance id that exists follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: every use of an id without a usable engine (`synthesize`, `updateParams`, `getSampleRate`, `getNumSpeakers`, the live overload) rejects with `TTS_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `TTS_INSTANCE_BUSY`. What happens to a synthesis that is running depends on its `operationId` (next paragraph).

**Re-create and destroy while a synthesis is running (cancel rule).** A `synthesize` call that carries an `operationId` has a cancel hook (`cancelTtsSynthesis(operationId)`), so a re-create or a destroy of the instance cancels it ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): it stops at its next chunk and `synthesize` rejects with `TTS_CANCELLED` and `name: 'AbortError'` (one shape for a `signal` stop and for this cancel). A synthesis without an `operationId` finishes on its lease; the re-create waits for it.

### `tts.synthesize(textIn, audioOut, options?)`

Buffer-to-buffer synthesis. Reads text from `textIn`, writes PCM into the empty `audioOut`. The `audioOut` must be created with `createEmptyOfflineAudioBuffer(sampleRate)` where `sampleRate` exactly matches the model output rate.

```ts
synthesize(
  textIn: OfflineTextBufferRef | OfflineTextBufferHandle,
  audioOut: OfflineAudioBufferRef | OfflineBufferHandle,
  options?: TtsSynthesisOptions
): Promise<void>
```

The model runs on a native background thread, so other SDK calls (buffers, player, `destroy()` of another engine) are not blocked while it generates. Batch syntheses still run one at a time, in call order.

```ts
await tts.synthesize(textBuf, audioBuf);                          // defaults
await tts.synthesize(textBuf, audioBuf, { sid: 1, speed: 0.9 }); // speaker + speed

// Power-user: app-phonemized Unicode codepoints (vits / matcha / kokoro / kitten).
// Text is ignored. ZipVoice ignores this field — use `tokens` instead.
await tts.synthesize(emptyTextBuf, audioBuf, {
  sid: 0,
  phonemeCodepoints: [[116, 601, 100, 101, 618]],
});

// ZipVoice (and pinyin-like frontends): phoneme strings, not tokens.txt IDs.
await tts.synthesize(textBuf, audioBuf, {
  tokens: [['ð', 'ə'], ['h', 'ɛ', 'l', 'oʊ']],
  voiceClone: { kind: 'zipvoice', referenceAudio, referenceText: 'the' },
});
```

`phonemeCodepoints` and `tokens` are exclusive on the TypeScript type. Runtime does not extra-guard a conflict — upstream then yields empty audio / `TTS_EMPTY_OUTPUT`.

**Timeline.** With `timeline: true` the result also says where each text segment landed in the audio, for example to highlight the sentence being spoken:

```ts
const result = await tts.synthesize(textBuf, audioBuf, {
  segmentation: { mode: 'auto' },
  timeline: true,
});
// result.timeline: { sampleRate, exact, segments: [{ utf16Start, utf16End, startSample, numSamples, skipped }] }
```

- `utf16Start` / `utf16End` are offsets into `textIn`; `startSample` / `numSamples` into `audioOut`.
- With `segmentation.mode: 'off'` there is one segment for the whole text.
- Segments skipped by `errorRecovery: 'skip'` have `skipped: true` (their audio is a short silence).
- `exact` is `false` when the spoken text differs from the buffer (`overlapChars > 0` or a text-rewriting policy such as `text_punctuation_assisted`); ranges are then approximate.
- The reader turns a timeline into sentence and word highlights: see [reader.md](reader.md#read-aloud).

### `tts.updateParams(options)`

Update noise/length scales: the engine is re-created from the same request (a re-create as above), so it takes the same busy and not-found rules, with one difference: an update never stops a live pipeline. While a live pipeline runs on the instance it rejects at once with `TTS_INSTANCE_BUSY` (stop the pipeline first); while a synthesis runs it waits for it (at most 10 s), then rejects with `TTS_INSTANCE_BUSY`. Pass `{}` for a no-op.

```ts
updateParams(options: TtsUpdateOptions): Promise<{ success: boolean; detectedModels: DetectedModelEntry[] }>
```

```ts
await tts.updateParams({ modelType: 'vits', modelOptions: { vits: { lengthScale: 1.2 } } });
```

### `tts.getModelInfo()`

```ts
getModelInfo(): Promise<TtsModelInfo>  // { sampleRate: number; numSpeakers: number }
```

```ts
const { sampleRate, numSpeakers } = await tts.getModelInfo();
```

### `tts.acceptsText`

```ts
readonly acceptsText: boolean
```

`false` when the engine cannot turn plain text into tokens (no lexicon loaded, and not Pocket, Supertonic or a VITS character-frontend model); `synthesize` then rejects text with `TTS_LEXICON_MISSING`. `true` does not mean the lexicon matches the text's language. Per-engine table: [Lexicons](#lexicons).

```ts
if (!tts.acceptsText) showLexiconPicker();
```

### `tts.getSampleRate()` / `tts.getNumSpeakers()`

```ts
const sr = await tts.getSampleRate();    // e.g. 22050
const n  = await tts.getNumSpeakers();  // 0 or 1 = single-speaker
```

### `tts.destroy()`

```ts
await tts.destroy(); // frees native TTS engine; do not call any method after this
```

## Buffer helpers (audiobuffer / textbuffer)

These are imported from their own sub-paths, not from `react-native-sherpa-onnx/tts`.

### `createOfflineTextBufferFromText(text, options?)`

```ts
// react-native-sherpa-onnx/textbuffer
createOfflineTextBufferFromText(
  text: string,
  options?: { lang?: string; emotion?: string; event?: string }
): Promise<OfflineTextBufferRef>
```

```ts
const buf = await createOfflineTextBufferFromText('Hello.');
// buf.bufferId → 'txt_off_...'
// buf.info.utf16Length → character count
await releasePipelineTextBuffer(buf); // when done
```

### `createEmptyOfflineAudioBuffer(sampleRate)`

```ts
// react-native-sherpa-onnx/audiobuffer
createEmptyOfflineAudioBuffer(sampleRate: number, channelCount?: 1): Promise<OfflineAudioBufferRef>
```

```ts
const buf = await createEmptyOfflineAudioBuffer(22050);
// buf.info.numSamples === 0 — synthesis fills it exactly once
```

> The output buffer's `sampleRate` must equal the model output rate — read it with `tts.getSampleRate()` before allocating. Each `createTts()` has a unique `instanceId`; do not use it after `destroy()`. Voice cloning (Zipvoice / Pocket only) requires an `OfflineAudioBuffer` reference, not raw samples.

### Convert output buffer to file

Use audio save helpers from `react-native-sherpa-onnx/audio`:

```ts
import { saveAudioAsFile, saveAudioAsWav16k } from 'react-native-sherpa-onnx/audio';

await saveAudioAsFile(audioBuf, { kind: 'fs', path: `${DocumentDirectoryPath}/speech.wav` }, 'wav');
await saveAudioAsFile(
  audioBuf,
  { kind: 'fs', path: `${DocumentDirectoryPath}/speech.mp3` },
  'mp3',
  { outputSampleRateHz: 44100 }
);
await saveAudioAsWav16k(audioBuf, { kind: 'fs', path: `${DocumentDirectoryPath}/speech_16k.wav` });
```

### `createOfflineAudioBufferFromFile(source, options?)`

```ts
createOfflineAudioBufferFromFile(
  source: FileSource,
  options?: AudioDecodeOptions
): Promise<OfflineAudioBufferRef>
```

```ts
// Load reference audio for voice cloning
const refBuf = await createOfflineAudioBufferFromFile({
  kind: 'fs',
  path: '/path/to/ref.wav',
});
await releasePipelineAudioBuffer(refBuf); // after synthesize
```

### `getPipelineAudioBufferInfo(bufferId)`

```ts
getPipelineAudioBufferInfo(bufferId: PipelineAudioBufferIdSource): Promise<PipelineAudioBufferInfo>
```

```ts
const info = await getPipelineAudioBufferInfo(audioBuf);
// info.numSamples, info.sampleRate, info.durationUs, info.channelCount
```

### `releasePipelineAudioBuffer(bufferId)` / `releasePipelineTextBuffer(bufferId)`

```ts
await releasePipelineAudioBuffer(audioBuf); // frees native audio buffer
await releasePipelineTextBuffer(textBuf);   // frees native text buffer
```

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| App-authored script | `OfflineTextBuffer` (`txt_off_*`) | Typical source via `createOfflineTextBufferFromText(...)`. |
| Offline STT output | `OfflineTextBuffer` (`txt_off_*`) | Common speech-to-speech and narration workflows. |
| Offline punctuation output | `OfflineTextBuffer` (`txt_off_*`) | Improves readability/prosody before synthesis. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Synthesized output | `OfflineAudioBuffer` (`off_*`) | `audioOut` must be empty and sample-rate matched to the model. |
| Audio save/export | `saveAudioAsFile(...)` | Persist WAV/MP3/Opus after synthesis. |
| Offline STT/alignment loopback | `OfflineAudioBuffer` (`off_*`) | Optional QA/transcript verification loop. |

```mermaid
flowchart LR
  A[OfflineTextBuffer] --> B[createTts().synthesize]
  B --> C[OfflineAudioBuffer]
  C --> D[Playback or saveAudioAsFile]
```

More end-to-end patterns: [feature-pipelines.md#tts-offline-patterns](feature-pipelines.md#tts-offline-patterns).

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `TtsSynthesisProgress` | throughout offline synthesize | `mode: 'off'` and `mode: 'auto'` |

### Progress semantics

One event drives the UI bar. Composition is always:

```text
fraction = (segmentIndex + clamp01(generateFraction)) / segmentCount
```

| Mode | Meaning |
| --- | --- |
| `off` | `segmentCount === 1` → `fraction === generateFraction` (Sherpa batch progress) |
| `auto` | Segment `i` owns bar slice `[i/N, (i+1)/N]`; Sherpa fills the slice |

- `fraction` is monotonic; the SDK emits `generateFraction: 1` after each segment and finishes at `1.0`.
- Optional label: `Segment ${segmentIndex + 1} / ${segmentCount}`.
- Sherpa `generateFraction` is **batch/sentence** based (`maxNumSentences`), not sample-exact. Short one-batch segments often jump `0 → 1` within their slice. Use `maxNumSentences: 1` at init for finer steps when needed.

```ts
const result = await tts.synthesize(textBuf, audioBuf, {
  segmentation: { mode: 'auto' },
  onProgress: (p) => {
    console.log(
      `${Math.round(p.fraction * 100)}% · segment ${p.segmentIndex + 1}/${p.segmentCount}`
    );
  },
});
```

Live overload uses `onSegment` only (no offline `onProgress`) — see [tts-live.md](tts-live.md#js-events).

## Types

### Core TTS types (`react-native-sherpa-onnx/tts`)

`FileSource` (used in `createTts` / init options) is imported from **`react-native-sherpa-onnx/fileio`**, not from the TTS entry.

| Type | Description |
| --- | --- |
| `TtsModelType` | `'vits' \| 'matcha' \| 'kokoro' \| 'kitten' \| 'pocket' \| 'zipvoice' \| 'supertonic' \| 'auto'` |
| `TTS_MODEL_TYPES` | Readonly runtime list |
| `isTtsModelType` | Runtime guard |
| `TtsInitializeOptions` | Discriminated union: concrete `modelType` required for `modelOptions` |
| `TtsAutoInitializeOptionsBase` | Shared fields of the auto init: `modelSource`, `provider?`, `numThreads?`, `debug?`, `ruleFsts?`, `ruleFars?` (`FileSource` or list), `maxNumSentences?`, `silenceScale?` |
| `TtsUpdateOptions` | Arg to `updateParams()` — same per-`modelType` coupling as init |
| `TtsSynthesisOptions` | `{ sid?, speed?, silenceScale?, numSteps?, lang?, extra?, voiceClone?, phonemeCodepoints?, tokens?, segmentation?, onProgress?, signal?, … }` — `numSteps` for **supertonic** (no clone), **zipvoice**, **pocket** (with `voiceClone`); `phonemeCodepoints` (vits/matcha/kokoro/kitten) or `tokens` (ZipVoice) are exclusive; see `supportsNumSteps` / `requiresVoiceCloneForNumSteps` |
| `OrchestrationErrorCode`, `isOrchestrationCancelledError` | Cancel error code (`ORCHESTRATION_CANCELLED`) and a guard for it |
| `TtsSynthesisProgress` | `{ fraction, segmentIndex, segmentCount, generateFraction, elapsedMs }` — composed offline progress; see [JS Events](#js-events) |
| `TtsPhonemeInput` | `{ phonemeCodepoints: number[][] } \| { tokens: string[][] }` — Unicode codepoints vs ZipVoice phoneme strings; not `tokens.txt` |
| `TtsKittenCustomConfig` | `{ ttsModel, tokens, voices, lexicon? }` — no `dataDir` |
| `TtsVoiceClone` | `TtsVoiceCloneZipvoice \| TtsVoiceClonePocket` |
| `TtsVoiceCloneZipvoice` | `{ kind: 'zipvoice'; referenceAudio: OfflineAudioBufferRef \| OfflineBufferHandle; referenceText: string }` |
| `TtsVoiceClonePocket` | `{ kind: 'pocket'; referenceAudio: OfflineAudioBufferRef \| OfflineBufferHandle; referenceText?: string }` |
| `TtsModelOptions` | Aggregate for native flattening — prefer init/update unions in app code |
| `TtsVitsModelOptions` | `{ noiseScale?, noiseScaleW?, lengthScale? }` |
| `TtsMatchaModelOptions` | `{ noiseScale?, lengthScale? }` |
| `TtsKokoroModelOptions` / `TtsKittenModelOptions` | `{ lengthScale? }` |
| `TtsEngine` | `synthesize`, `updateParams`, `getModelInfo`, `getSampleRate`, `getNumSpeakers`, `destroy` |
| `TtsModelInfo` | `{ sampleRate: number; numSpeakers: number }` |
| `TtsDetectModelResult` | Return of `detectTtsModel()` |
| `DetectedModelEntry` | `{ type: string; modelDir: string }` |
| `DetectionSource` | Trace literals from native detection |
| `SubtitleMode` | `'off' \| 'proportional' \| 'estimated' \| 'accurate'` (streaming path only) |
| `SubtitleGranularity` | `'sentence' \| 'word' \| 'character'` (streaming path only) |
| `SaveAudioTarget` / `SaveAudioTargetFile` / `SaveAudioTargetAndroidContent` | File-path or Android SAF targets used by app-level persistence flows |

### Buffer types (`react-native-sherpa-onnx/audiobuffer` / `react-native-sherpa-onnx/textbuffer`)

| Type | Description |
| --- | --- |
| `OfflineAudioBufferRef` | `{ info: OfflineAudioBufferInfo; bufferId: OfflineBufferHandle }` |
| `OfflineAudioBufferInfo` | `{ bufferId, sampleRate, channelCount, numSamples, durationUs }` |
| `OfflineBufferHandle` | Branded string `off_*` |
| `OfflineTextBufferRef` | `{ info: OfflineTextBufferInfo; bufferId: OfflineTextBufferHandle }` |
| `OfflineTextBufferHandle` | Branded string `txt_off_*` |
| `PipelineAudioBufferInfo` | Union of offline + live info |

### Additional exported types

- `TtsInitializeOptionsShared` — Common `createTts` initialization options.
- `TtsAutoInitializeOptions`, `TtsCustomInitializeOptions` — Auto-detect and explicit-file initialization options.
- `TtsConcreteModelType` — TTS family selected after resolving `auto`.
- `TtsInitializeOptionsAuto`, `TtsInitializeOptionsVits`, `TtsInitializeOptionsMatcha`, `TtsInitializeOptionsKokoro`, `TtsInitializeOptionsKitten`, `TtsInitializeOptionsPocket`, `TtsInitializeOptionsZipvoice`, `TtsInitializeOptionsSupertonic` — Per-family variants of `TtsInitializeOptions`, including the auto-detect variant.
- `TtsPocketModelOptions`, `TtsSupertonicModelOptions` — Model options specific to Pocket and Supertonic.
- `TtsUpdateOptionsEmpty` — Empty runtime update options for models without configurable runtime fields.
- `TtsTimeline`, `TtsTimelineSegment` — Text-to-audio timeline returned by synthesis and the shape of each timeline segment.
- `TtsCustomConfig`, `TtsCustomConfigByModelType`, `TtsCustomPathKey` — Explicit model file layout, its per-family mapping, and available file field names.
- `TtsKokoroCustomConfig`, `TtsVitsCustomConfig` — Custom model file layouts for Kokoro and VITS.
- `ModelDetectResultBase` — Common metadata fields shared by model detection results.
- `TtsLexiconLanguage` — Language entry reported from a detected TTS pack's lexicons.
- `OrchestrationCancelledError` — The `AbortError` recognized by `isOrchestrationCancelledError` with code `ORCHESTRATION_CANCELLED`.

## Error codes

- Import `TtsErrorCode` as a type from `react-native-sherpa-onnx/tts` for the corresponding code strings.

| Code | Thrown by | Cause |
| --- | --- | --- |
| `TTS_BUFFER_NOT_FOUND` | `synthesize` | `textInBufferId`, `audioOutBufferId` or `referenceAudioBufferId` (voice clone) not in registry — buffer was released or never created; the reference buffer also when it is empty |
| `TTS_BUFFER_KIND_MISMATCH` | `synthesize` | Text buffer ID does not start with `txt_off_`, audio output buffer ID does not start with `off_`, or the reference buffer (voice clone) is not an offline audio buffer — wrong buffer type passed |
| `TTS_BUFFER_EMPTY` | `synthesize` | Text buffer has no text content, and neither `phonemeCodepoints` nor `tokens` was set; also the reference audio (voice clone) holds no samples |
| `TTS_AUDIO_OUT_ALREADY_POPULATED` | `synthesize` | `audioOut` already has samples, or it maps a file (a file-backed buffer is refused, whatever it holds; the output must be an empty in-memory buffer) — create a new `createEmptyOfflineAudioBuffer` each call |
| `TTS_SAMPLE_RATE_MISMATCH` | `synthesize` | `audioOut.sampleRate` ≠ model output rate — use `tts.getSampleRate()` to allocate |
| `TTS_GENERATE_FAILED` | `synthesize` | Model-level synthesis failed (the message carries the native error text), or voice clone on unsupported model type |
| `TTS_INSTANCE_NOT_FOUND` | `synthesize`, `getSampleRate`, `getNumSpeakers`, `updateParams`, live `synthesize` | No usable engine for that `instanceId`: not created, destroyed, or its re-create failed. Also the code of a live pipeline whose engine was released. A method of an engine object after its own `destroy()` throws `TTS_DESTROYED` in JS instead (no native call). |
| `TTS_INSTANCE_BUSY` | `createTts` (re-create), `updateParams` | Another create of the instance runs, or a running use of its engine (or the release of a destroyed instance's engine) did not end within 10 s; `updateParams` also while a live pipeline runs on the instance. The engine is left as it was. Never thrown by `destroy` |
| `TTS_INVALID_ARGUMENT` | any native TTS call | A missing `instanceId`; a generation or init option that is not usable (named in the message); also a live/offline overload mismatch |
| `TTS_INVALID_ARGUMENT` + `lexicon` | `createTts` | The `lexicon` option does not fit the model type (an array for `vits`, any lexicon for `pocket` / `supertonic`), is empty, or a path contains ','. Native init rejects the same cases, and a `lexicon` combined with `lexiconLanguageId`, with `TTS_INVALID_ARGUMENT` |
| `TTS_LEXICON_MISSING` | `synthesize` (batch, streaming, live pipeline) | Plain text was given while `tts.acceptsText` is `false`: the engine has no lexicon and no built-in text frontend, so every word would be dropped. Pass `lexicon` at init, or synthesize with `tokens` / `phonemeCodepoints`. Never thrown by `createTts` |
| `TTS_EMPTY_OUTPUT` | `synthesize` | The model ran without an error but returned no audio for non-empty input. Upstream skips text it cannot speak without saying why, so the message names the usual causes per model (for ZipVoice: words missing from the loaded lexicons, or text too short for the reference audio and speed) |
| `TTS_NUM_STEPS_UNSUPPORTED` | `synthesize` | `numSteps` set on a vits / matcha / kokoro / kitten model |
| `TTS_NUM_STEPS_REQUIRES_VOICE_CLONE` | `synthesize` | `numSteps` set on Zipvoice / Pocket without `voiceClone.referenceAudio` |
| `TTS_INIT_FAILED` | `createTts` | Native init or model detection failed; also a missing `modelDir` (auto) or `modelType` / `modelPaths` (custom). The message carries the reason. `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `TTS_PROVIDER_FAILED` | `createTts`, runs after init | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | `createTts` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `TTS_DETECT_FAILED` | `detectTtsModel` | Model detection failed |
| `TTS_QUERY_FAILED` | `getSampleRate`, `getNumSpeakers` | The native query failed |
| `TTS_DESTROY_FAILED` | `destroy` | The native release failed unexpectedly. An unknown id resolves and a destroy is never busy. On both platforms, a destroy that runs out of memory rejects with `TTS_OUT_OF_MEMORY`. |
| `TTS_DESTROYED` | any engine method | The engine was used after `destroy()` |
| `TTS_CANCELLED` | `synthesize`, native `synthesizeTts` | The call was stopped: `signal` aborted, `cancelTtsSynthesis(operationId)`, or a destroy or re-create of the instance during the run. `synthesize` always rejects with `name: 'AbortError'` |
| `TTS_OUT_OF_MEMORY` | `synthesize`, `createTts` | Not enough memory for offline synthesis (also when the model fails to allocate memory during generation), or to load the model. Prefer streaming TTS for large inputs, or chunk offline work with the segmentation engine ([segmentation-engine.md](./segmentation-engine.md)). Native reject text references the same doc path. |

## Troubleshooting

| Symptom | Cause | Fix |
| --- | --- | --- |
| `TTS_SAMPLE_RATE_MISMATCH` | Wrong sample rate on `createEmptyOfflineAudioBuffer` | Call `tts.getSampleRate()` first and pass that value |
| `TTS_AUDIO_OUT_ALREADY_POPULATED` | Reusing the same `audioBuf` for a second call | Create a fresh buffer per `synthesize` call |
| `TTS_BUFFER_NOT_FOUND` | Buffer released before `synthesize` | Release **after** synthesis in a `finally` block |
| `TTS_GENERATE_FAILED` + Zipvoice | `referenceText` empty or missing | `voiceClone.referenceText` must be non-empty for Zipvoice |
| `TTS_GENERATE_FAILED` + cloning | Non-Zipvoice/Pocket model with `voiceClone` | Only Zipvoice and Pocket support voice cloning |
| `TTS_EMPTY_OUTPUT` + Zipvoice | No word of the text is in the loaded lexicons (English text without an English lexicon), or the text is very short for the reference clip | Load `lexicon-en-us.txt` too (see [ZipVoice lexicons](#2-voice-cloning-zipvoice--pocket)); use a longer text, a shorter reference clip or a lower `speed` |
| ZipVoice output short and unintelligible | English words missing from the lexicons are skipped, in the text and in `referenceText` | Load `lexicon-en-us.txt` next to the zh lexicon (`lexicon: [zh, en]`) |
| `TTS_LEXICON_MISSING` on `synthesize` | The model was started without a lexicon (`tts.acceptsText` is `false`) | Pass `lexicon` at init ([Lexicons](#lexicons)), or give `tokens` / `phonemeCodepoints` |
| `TTS_EMPTY_OUTPUT` on a model with a lexicon | No word of the text is in the loaded lexicons | Load the lexicon of the text's language ([Lexicons](#lexicons)) |
| `TTS_NUM_STEPS_UNSUPPORTED` | `numSteps` on vits/matcha/kokoro/kitten | Use Supertonic, Zipvoice, or Pocket; or omit `numSteps` |
| `TTS_NUM_STEPS_REQUIRES_VOICE_CLONE` | `numSteps` on Zipvoice/Pocket without `voiceClone` | Pass `voiceClone.referenceAudio` |
| Memory grows over time | Buffers not released | Always call `releasePipelineAudioBuffer` / `releasePipelineTextBuffer` after use |
| Init throws with `modelOptions` | `modelType: 'auto'` or omitted | Set explicit `modelType` before passing `modelOptions` |
| Methods throw after `destroy` | Engine already released | Create a new engine via `createTts()` |

## Use case examples

<details>
<summary>Synthesize and save to WAV (standard flow)</summary>

Create a text buffer, synthesize into an offline audio buffer, then export WAV for sharing or playback.

```ts
import { createTts } from 'react-native-sherpa-onnx/tts';
import { createOfflineTextBufferFromText, releasePipelineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';
import { createEmptyOfflineAudioBuffer, releasePipelineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

const tts = await createTts({
  modelSource: { kind: 'fs', path: '/path/to/kokoro' },
  modelType: 'kokoro',
  numThreads: 2,
});
const sr = await tts.getSampleRate();

const textBuf = await createOfflineTextBufferFromText('Good morning, how can I help you today?');
const audioBuf = await createEmptyOfflineAudioBuffer(sr);
try {
  await tts.synthesize(textBuf, audioBuf, { sid: 0, speed: 1.0 });
  await saveAudioAsFile(audioBuf, { kind: 'fs', path: '/output/speech.wav' }, 'wav');
} finally {
  await releasePipelineTextBuffer(textBuf);
  await releasePipelineAudioBuffer(audioBuf);
}
await tts.destroy();
```

</details>

<details>
<summary>Synthesize a long document with segmentation (OOM mitigation)</summary>

Split a large text buffer into sentence-level chunks and synthesize each with the offline engine, keeping peak RAM bounded. Quality may degrade slightly at segment boundaries.

```ts
const tts = await createTts({ modelSource: { kind: 'fs', path: '/path/to/vits' }, modelType: 'vits' });
const sr = await tts.getSampleRate();

const longText = '...'; // several hundred words
const textBuf = await createOfflineTextBufferFromText(longText);
const audioBuf = await createEmptyOfflineAudioBuffer(sr);
try {
  const result = await tts.synthesize(textBuf, audioBuf, {
    segmentation: { mode: 'auto' }, // default policy: text_synthetic_auto, maxLengthChars: 500
    errorRecovery: 'skip',
    onProgress: (p) =>
      console.log(
        `${Math.round(p.fraction * 100)}% · segment ${p.segmentIndex + 1}/${p.segmentCount}`
      ),
  });
  console.log(result.status, result.totalSegments);
  await saveAudioAsFile(audioBuf, { kind: 'fs', path: '/output/long.wav' }, 'wav');
} finally {
  await releasePipelineTextBuffer(textBuf);
  await releasePipelineAudioBuffer(audioBuf);
}
await tts.destroy();
```

See [segmentation-engine.md](segmentation-engine.md) for policy tuning.

</details>

<details>
<summary>Voice cloning with Pocket model</summary>

Pass a reference WAV via `voiceClone` so Pocket synthesizes the prompt text in that speaker's timbre.

```ts
import { createTts } from 'react-native-sherpa-onnx/tts';
import { createOfflineTextBufferFromText, releasePipelineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';
import {
  createEmptyOfflineAudioBuffer,
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

const tts = await createTts({ modelSource: { kind: 'fs', path: '/path/to/pocket' }, modelType: 'pocket' });
const sr = await tts.getSampleRate();

const refAudio = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/reference.wav' });
const textBuf = await createOfflineTextBufferFromText('Cloning this voice for the demo.');
const audioBuf = await createEmptyOfflineAudioBuffer(sr);
try {
  await tts.synthesize(textBuf, audioBuf, {
    voiceClone: { kind: 'pocket', referenceAudio: refAudio },
  });
} finally {
  await releasePipelineAudioBuffer(refAudio);
  await releasePipelineTextBuffer(textBuf);
  await releasePipelineAudioBuffer(audioBuf);
}
await tts.destroy();
```

</details>

## Example app


| ![Offline TTS: model choices, output device and text to synthesize](./images/example/tts_1.png) | ![Offline TTS: model information and synthesis option fields](./images/example/tts_2.png) | ![Offline TTS: generated audio summary, Save and generated buffer list](./images/example/tts_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Text-to-Speech (offline) screen — left: step 1, the TTS model choices, with the output device and the text to synthesize; middle: the model information and the synthesis options (speaker, speed, scales); right: the generated audio summary with the Save control and the generated buffer with Play and Delete.*


The monorepo example exposes **Text-to-Speech (offline)** (`example/src/screens/tts/OfflineTTSScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#text-to-speech-offline).

---

## See also

- [tts-live.md](tts-live.md) — live overload (offline weights on live text/audio buffers)
- [android-system-tts.md](android-system-tts.md) — register as an Android system TTS engine (Kotlin-only)
- [alignment-offline.md](alignment-offline.md) — `alignTextToAudio`, subtitle timing, alignment models
- [execution-providers.md](execution-providers.md) — ORT execution providers
- [download-manager.md](download-manager.md) — downloading TTS models (`ModelCategory.Tts`)
- [model-languages.md](model-languages.md) — language hint helpers and `detectTtsModel(...).languages`
- [README — Breaking changes in 1.0.0](../README.md)


## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
