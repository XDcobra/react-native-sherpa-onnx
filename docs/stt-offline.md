# Offline Speech-to-Text (STT)

## Introduction

On-device batch transcription with a **pipeline-first** API. Returns transcribed text with optional token-level timestamps and metadata into an offline text buffer.

Import path: **`react-native-sherpa-onnx/stt`**.

For live/real-time recognition, see [Streaming STT](stt-streaming.md).

## Quick start

Offline STT requires mono PCM. A buffer with more than one channel rejects with `AUDIO_INVALID_ARGUMENT`.

### `createStt`, `modelOptions`, and `setConfig`

This example skips most buffer ceremony; it shows **how to initialize** the offline engine and **where model-specific knobs live**. Only the `modelOptions.*` block that matches **`modelType`** is applied (e.g. `modelOptions.whisper` is ignored for a paraformer pack).

The option blocks are parsed once, in shared native code, with their types kept (numbers stay numbers), so large whole numbers are safe on both platforms (`funasrNano: { seed: 123456789 }`). An empty block (`funasrNano: {}`) is the same as no block, keys you omit keep the model's own defaults, and a value of the wrong type (for example a string for `seed`), an integer option that is not a whole number (`tailPaddings: 1.5` is rejected, not rounded) or outside the 32-bit range, a float beyond the float range, or an array/object value rejects the init with `STT_INIT_FAILED` (the message names `modelOptions.<block>` and the key). Keys the native side does not know are ignored. `dither` is accepted but currently has no effect on either platform. The Qwen3 `hotwords` list is split at `,`, `，` and line breaks and trimmed of Unicode spaces in the shared native code.

```ts
import { createStt } from 'react-native-sherpa-onnx/stt';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyOfflineTextBuffer,
  getOfflineTextBufferTextSlice,
  getPipelineTextBufferInfo,
  releasePipelineTextBuffer,
  type OfflineTextBufferInfo,
} from 'react-native-sherpa-onnx/textbuffer';

// --- Init-time: paths, hardware, hotwords (transducer / NeMo transducer), rules, debug ---
const engine = await createStt({
  modelSource: { kind: 'fs', path: '/absolute/path/to/stt-model-dir' },
  modelType: 'whisper', // or 'transducer', 'paraformer', … — see SttInitializeOptions / STT_MODEL_TYPES
  quantization: 'int8',
  numThreads: 4,
  provider: 'cpu',
  debug: false,
  // hotwordsFile / hotwordsScore / modelingUnit / bpeVocab — when model supports hotwords; see hotwords.md
  // ruleFsts / ruleFars — optional WFST resources
  modelOptions: {
    // Only the branch matching `modelType` is read by native (others ignored).
    whisper: {
      language: 'en',
      task: 'transcribe', // or 'translate' → English text for multilingual Whisper
      enableTokenTimestamps: false,
      enableSegmentTimestamps: false,
    },
    // senseVoice: { language: 'auto', enableItn: true },
    // canary: { srcLang: 'en', tgtLang: 'en', enablePunctuation: true },
    // … see SttModelOptions in `react-native-sherpa-onnx/stt`
  },
});

// --- Runtime (same engine): decoding / hotwords / rules without reloading weights ---
// Relevant for transducer / CTC-style decoders; some fields no-op on other families.
await engine.setConfig({
  decodingMethod: 'modified_beam_search',
  maxActivePaths: 8,
  blankPenalty: 0.0,
  // hotwordsFile / hotwordsScore / ruleFsts / ruleFars can also be updated here
});

const audio = await createOfflineAudioBufferFromFile({
  kind: 'fs',
  path: '/absolute/path/audio.wav',
});
const textOut = await createEmptyOfflineTextBuffer();
try {
  await engine.transcribe(audio, textOut);
  const info = (await getPipelineTextBufferInfo(textOut)) as OfflineTextBufferInfo;
  const text = await getOfflineTextBufferTextSlice(textOut, 0, info.utf16Length);
  console.log(text);
} finally {
  await releasePipelineAudioBuffer(audio);
  await releasePipelineTextBuffer(textOut);
}

await engine.destroy();
```

Types: **`SttInitializeOptions`** (init), **`SttModelOptions`** / per-family options (**`SttWhisperModelOptions`**, …), **`SttRuntimeConfig`** (**`setConfig`**). Full signatures: [API reference](#api-reference) below; hotword fields: [hotwords.md](hotwords.md).

### Detect, transcribe, read text (tokens optional)

```ts
import { createStt, detectSttModel } from 'react-native-sherpa-onnx/stt';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyOfflineTextBuffer,
  getOfflineTextBufferTextSlice,
  getPipelineTextBufferInfo,
  releasePipelineTextBuffer,
  getOfflineTextBufferTokensSlice,
  type OfflineTextBufferInfo,
} from 'react-native-sherpa-onnx/textbuffer';

const modelPath = { kind: 'app', base: 'apkAsset', path: 'models/sherpa-onnx-whisper-tiny-en' };

const det = await detectSttModel({ kind: 'app', base: 'apkAsset', path: 'models/sherpa-onnx-whisper-tiny-en' });
if (!det.success) throw new Error(det.error ?? 'STT detection failed');

const engine = await createStt({
  modelSource: modelPath,
  modelType: (det.modelType as any) ?? 'auto',
  quantization: 'int8',
  numThreads: 2,
});

const audio = await createOfflineAudioBufferFromFile({
  kind: 'fs',
  path: '/absolute/path/audio.wav',
});
const textOut = await createEmptyOfflineTextBuffer();

try {
  await engine.transcribe(audio, textOut);
  const info = (await getPipelineTextBufferInfo(textOut)) as OfflineTextBufferInfo;
  const text = await getOfflineTextBufferTextSlice(textOut, 0, info.utf16Length);
  console.log(text);

  // Token ids (use getOfflineTextBuffer* for timestamps, etc.):
  const tokens = await getOfflineTextBufferTokensSlice(textOut, 0, info.tokenCount);
  console.log(tokens.slice(0, 8));
} finally {
  await releasePipelineAudioBuffer(audio);
  await releasePipelineTextBuffer(textOut);
}
await engine.destroy();
```

`transcribe` accepts **`OfflineAudioBufferRef`**, a branded offline handle, or a raw **`bufferId` string**; the same applies to **`textOut`**. Prefer passing **refs** so call sites stay typed (see [audiobuffer — offline](audiobuffer-offline.md) / [textbuffer — offline](textbuffer-offline.md)). Timestamps, durations, lang, emotion, and other dimensions use the matching **`getOfflineTextBuffer*`** helpers; see [textbuffer-offline.md](textbuffer-offline.md).

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`OfflineAudioBuffer`](audiobuffer-offline.md) | File-backed or in-memory PCM |
| **Text out** | [`OfflineTextBuffer`](textbuffer-offline.md) | Empty buffer from `createEmptyOfflineTextBuffer`; STT writes hypothesis + optional token/timestamp metadata |
| **Engine** | `SttEngine` via `createStt` | `transcribe`, `setConfig`, `destroy` |

## Segmentation (Optional)

Long audio in one `transcribe` call can exhaust device RAM. Auto mode splits the audio buffer into chunks, runs the STT model on each, and concatenates results in order — lower peak RAM with a small quality tradeoff at boundaries.

**Modes:** `'off'` (default — whole buffer in one pass) | `'auto'` (policy-driven chunks). `'manual'` is not supported.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `speech_energy_silence` | ✅ **Default** | Silence/low-energy boundaries; natural split points |
| `continuous_frames` | ✅ | Fixed-interval checkpoints; `checkpointIntervalMs` |
| Text evaluators | ❌ | Audio-domain input only |

```ts
const result = await engine.transcribe(audio, textOut, {
  segmentation: {
    mode: 'auto',
    // policy defaults to speech_energy_silence
  },
  errorRecovery: 'skip',
  maxRetriesPerSegment: 2,
});
```

> **Whisper 30 s window:** Whisper's encoder uses a fixed 30-second mel-spectrogram window. Keep `maxSegmentMs` ≤ 30 000 ms for Whisper models (`policy: { evaluator: 'speech_energy_silence', maxSegmentMs: 25000 }`). See [openai/whisper#1118](https://github.com/openai/whisper/discussions/1118). Does not apply to transducer, paraformer, or SenseVoice.

**Tokens and timestamps.** A segmented run writes the tokens of all parts to `textOut` in text order, with timestamps (and durations, both in µs) as a single-shot run would: each timestamp counts from the start of the whole input, not of its part. When one part has no timestamps (or not one per token), `textOut` gets the tokens without timestamps rather than arrays of different lengths. Read them with `getOfflineTextBufferTokensSlice` / `getOfflineTextBufferTimestampsSlice` ([textbuffer-offline.md](textbuffer-offline.md)).

**Language, emotion and event.** Models that report them (SenseVoice: all three; Whisper: language) keep them on a segmented run. Each part's value is on its `onSegment` payload and its text segment in `textOut`; a part without one has no field. `textOut` itself (`getOfflineTextBufferLang` / `Emotion` / `Event`) gets one value per field: the one that covers the most audio time across the parts, the earliest part on a tie, empty when no part has one.

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Memory planning: [memory-and-models.md](memory-and-models.md).

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `transducer`, `nemo_transducer` | `encoder*.onnx`, `decoder*.onnx`, `joiner*.onnx`, `tokens.txt` (optional `bpeVocab`) | `encoder`, `decoder`, `joiner`, `tokens` |
| `paraformer` | `model*.onnx` or paraformer model, `tokens.txt` | `paraformerModel` or `encoder`+`decoder`, `tokens` |
| `zipformer_ctc`, `ctc`, `nemo_ctc`, `wenet_ctc`, `sense_voice`, `telespeech_ctc`, `tone_ctc` | `model*.onnx`, `tokens.txt` | `ctcModel`, `tokens` |
| `whisper` | `encoder*.onnx`, `decoder*.onnx`, `tokens.txt` | `whisperEncoder`, `whisperDecoder`, `tokens` |
| `qwen3_asr` | qwen3 frontend / encoder / decoder / tokenizer files | family-specific keys |
| `cohere_transcribe` | cohere encoder / decoder, `tokens.txt` | family-specific keys |
| `fire_red_asr`, `canary` | encoder, decoder | family-specific keys |
| `moonshine`, `moonshine_v2`, `dolphin`, `omnilingual`, `medasr`, `funasr_nano` | model-family specific | query `getCustomModelPathRequirements('stt', modelType)` |
| QNN pack of `sense_voice`, `zipformer_ctc` / `ctc`, `nemo_ctc` | `model.bin`, `tokens.txt` | `qnnModel`, `tokens` |
| QNN pack of `paraformer` | `encoder.bin`, `predictor.bin`, `decoder.bin`, `tokens.txt` | `qnnEncoder`, `qnnPredictor`, `qnnDecoder`, `tokens` |
| QNN pack of `transducer`, `nemo_transducer` | `encoder.bin`, `decoder.bin`, `joiner.bin`, `tokens.txt` | `qnnEncoder`, `qnnDecoder`, `qnnJoiner`, `tokens` |
| QNN pack of `whisper`, `moonshine` | `encoder.bin`, `decoder.bin`, `tokens.txt` | `qnnEncoder`, `qnnDecoder`, `tokens` |

The `qnn*` keys take the QNN context binaries of a QNN pack instead of the model type's ONNX keys (they are optional in `getCustomModelPathRequirements`; when one is given, the QNN set replaces the ONNX set). Mixing them with ONNX keys, a key the model type does not take, or a context binary path that is not a regular file (a folder) rejects with `STT_INVALID_ARGUMENT` before anything is created; a path that does not exist rejects with `FILEIO_NOT_FOUND`, as for every `customConfig` file. Such an engine runs only with `provider: ['qnn']`: see [Running a QNN pack](execution-providers.md#running-a-qnn-pack).

Validate category: **`stt`**. Overview: [README — Speech-to-Text](../README.md#supported-model-types) · detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Stt`).

```ts
import { createStt } from 'react-native-sherpa-onnx/stt';

const engine = await createStt({
  initMode: 'custom',
  modelType: 'transducer',
  customConfig: {
    encoder: { kind: 'fs', path: '/data/models/encoder.onnx' },
    decoder: { kind: 'fs', path: '/data/models/decoder.onnx' },
    joiner: { kind: 'fs', path: '/data/models/joiner.onnx' },
    tokens: { kind: 'fs', path: '/data/models/tokens.txt' },
  },
  hotwordsFile: { kind: 'fs', path: '/data/hotwords.txt' },
});
```

```ts
// A QNN pack (sherpa-onnx-qnn-<SoC>-binary-...), custom init: the same configuration as auto-detect.
const qnnEngine = await createStt({
  initMode: 'custom',
  modelType: 'sense_voice',
  customConfig: {
    qnnModel: { kind: 'fs', path: `${packDir}/model.bin` },
    tokens: { kind: 'fs', path: `${packDir}/tokens.txt` },
  },
  provider: ['qnn'],
});
```

## API reference

### `detectSttModel(source, options?)`

File-based detection **without** initializing the engine. Use before `createStt` to get `modelType` and confirm pack layout. Unified cross-feature detection: [model-detect.md](model-detect.md).

On folder scans, `paths` contains resolved non-empty config keys (`encoder`, `tokens`, `whisperEncoder`, …) suitable for custom init or `validateCustomModelPaths`. For `FileSource` resolution problems, the promise can reject with `FILEIO_*` errors before native detection runs.

```ts
function detectSttModel(
  source: FileSource,
  options?: { quantization?: QuantizationPreference; modelType?: SttModelType; assetName?: string; debug?: boolean }
): Promise<SttDetectModelResult>;
```

```ts
const det = await detectSttModel({ kind: 'fs', path: '/absolute/path/to/sherpa-onnx-whisper-tiny-en' });
console.log(det.success, det.modelType, det.detectedModels, det.paths);
```

### `createStt(options)`

Creates an offline `SttEngine`. Accepts `SttInitializeOptions` (full config) or a bare `FileSource` (auto-detect shorthand). Each engine gets a unique `instanceId`; call **`destroy()`** when done.

The initialization result's `modelType` identifies the selected recognizer family when the
model directory matches more than one family.

```ts
function createStt(options: SttInitializeOptions | FileSource): Promise<SttEngine>;
```

```ts
const engine = await createStt({
  modelSource: { kind: 'fs', path: '/absolute/path/model' },
  modelType: 'auto',
});
```

The shared native code (one C++ resolve for Android and iOS) applies every default and range rule; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |
| `hotwordsScore` | any number, negative values included, default 1.5 |
| `dither` | number ≥ 0, default 0.0 (accepted, no runtime effect) |

An option value that is not usable rejects with `STT_INVALID_ARGUMENT` naming the option, before any model file is read and before a running engine of the same instance is touched: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded) or outside the 32-bit range, a number that is not finite or beyond the float range, a negative `dither`, a malformed `modelOptions` value, a hotwords file the model kind cannot use or that is not valid, a `modelingUnit` that is unknown or needs a missing `bpeVocab`, or a value of the wrong type. So does an unknown `modelType`, a custom init without `modelType` or `customConfig` (or with required paths missing in it), a QNN context binary that is not a file, and an `initMode` other than `'auto'` / `'custom'`. With `initMode: 'auto'`, `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `STT_INIT_FAILED`, `STT_PROVIDER_FAILED` or `STT_OUT_OF_MEMORY`. `engine.setConfig` reads `decodingMethod`, `maxActivePaths`, `hotwordsScore`, `blankPenalty`, `hotwordsFile`, `ruleFsts` and `ruleFars` with the same rules (`maxActivePaths` below 1 is not applied; `hotwordsScore` and `blankPenalty` keep negative values).

**Re-creating an instance.** Creating an engine again under an instance id that exists follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: every later use (`transcribe`, `setConfig`, the live overload) of an id without a usable engine rejects with `STT_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `STT_INSTANCE_BUSY`.

**Re-init and destroy while a run is going on.** A transcription (`transcribe`) has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A re-init waits for it, a destroy does not ([engine lifecycle](engine-lifecycle.md#destroy)).

### `engine.transcribe(audio, textOut, options?)`

Writes recognition output into the given **offline text buffer**. Resolves when native transcription finishes (or throws on failure).

**Failure code.** A failed run throws an `Error` whose `code` is the native code of the failure (for example `STT_OUT_OF_MEMORY`), like a native rejection; the message starts with it as `CODE: detail`. The code is also on `failedSegment.code` / `skippedSegments[i].code` of the results that report failures instead of throwing (offline enhancement, separation, punctuation, text-to-speech, ...).

```ts
transcribe(
  audio: OfflineAudioBufferRef | OfflineBufferHandle | string,
  textOut: OfflineTextBufferRef | OfflineTextBufferHandle | string,
  options?: SttTranscribeOptions
): Promise<SttTranscribeResult>;
```

```ts
await engine.transcribe(audio, textOut);
```

**Per-segment results.** `onSegment` is called as each part finishes, with its text and position in the input audio. You do not need to read the segment buffers or the link map after the run. Skipped and failed segments get no call. With `segmentation.mode: 'off'` it is called once for the whole audio. Errors thrown by the callback are ignored.

```ts
await engine.transcribe(audio, textOut, {
  segmentation: { mode: 'auto' },
  onSegment: (s) => console.log(s.segmentIndex, s.startUs, s.endUs, s.text),
});
```

**Cancel.** Pass an `AbortSignal` as `signal`. It is checked before the call starts and before each segment and retry. A segment that is already running in native code finishes first, so a run stops at segment granularity; with `segmentation.mode: 'off'` only an abort before the start has an effect. On abort the promise rejects with an error whose `name` is `'AbortError'` and `code` is `'ORCHESTRATION_CANCELLED'`, and `textOut` stays empty. If the signal aborts while the last segment runs, the call still resolves.

```ts
import { isOrchestrationCancelledError } from 'react-native-sherpa-onnx/stt';

const controller = new AbortController();
try {
  await engine.transcribe(audio, textOut, {
    segmentation: { mode: 'auto' },
    signal: controller.signal,
  });
} catch (e) {
  if (!isOrchestrationCancelledError(e)) throw e;
}
// elsewhere: controller.abort();
```

### `engine.setConfig(options)`

Update decoding method, hotwords, rules, or blank penalty without re-creating the engine.

```ts
setConfig(options: SttRuntimeConfig): Promise<void>;
```

```ts
await engine.setConfig({ decodingMethod: 'modified_beam_search', maxActivePaths: 8 });
```

### `engine.destroy()`

Stops the live pipeline of the engine, drops the instance at once (a later use of the id rejects with `STT_INSTANCE_NOT_FOUND`) and resolves without waiting; a `transcribe` that is still running finishes on its engine, and the native recognizer is released when that last use ends. Does not release pipeline buffers you still own.

```ts
destroy(): Promise<void>;
```

```ts
await engine.destroy();
```

## Live overload (offline weights, live consumption)

> Mandatory `segmentation.policy`. Commit-only — no partials.

The offline STT engine can drive a live pipeline (mic input) directly. This is useful when you have a high-quality offline model (like Whisper) and want to use it for live transcription without a separate streaming-optimized model. A second live start on the same engine rejects with `STT_PIPELINE_ALREADY_RUNNING`. `completed` resolves with `reason: 'outputFinalized'` when the output text buffer is finalized while the pipeline runs.

```ts
const engine = await createStt({ /* offline init */ });
const pipeline = await engine.transcribe(liveAudio, liveText, {
  segmentation: { 
    mode: 'auto',
    policy: { evaluator: 'speech_energy_silence', maxSegmentMs: 10000 } 
  },
});

// pipeline.stop() / .flush() / .completed as usual
const completion = await pipeline.completed;
console.log(`Processed ${completion.unitsRead} audio samples`);
```

| Aspect | Live overload (`createStt`) | Streaming engine (`createStreamingStt`) |
| --- | --- | --- |
| Decoder | offline (monolithic) | online (incremental) |
| Partials | no (commit-only) | yes (mid-utterance hypotheses) |
| Latency | Per-segment (higher) | Per-chunk (lower) |
| Accuracy | Usually higher (full context) | Balanced for speed |

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| File decode path | `OfflineAudioBuffer` (`off_*`) | Typical batch source via `createOfflineAudioBufferFromFile(...)`. |
| Sample ingestion path | `OfflineAudioBuffer` (`off_*`) | Use `createOfflineAudioBufferFromSamples(...)` for app-owned PCM. |
| Offline enhancement | `OfflineAudioBuffer` (`off_*`) | Common denoise-before-STT chain for noisy recordings. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Transcript storage | `OfflineTextBuffer` (`txt_off_*`) | `textOut` must be empty before `transcribe(...)`. |
| Offline punctuation | `OfflineTextBuffer` (`txt_off_*`) | Normalize punctuation before voice or subtitle pipelines. |
| Offline TTS or alignment | `OfflineTextBuffer` (`txt_off_*`) | Reuse transcript in synthesis or timestamp generation flows. |

```mermaid
flowchart LR
  A[OfflineAudioBuffer] --> B[createStt().transcribe]
  B --> C[OfflineTextBuffer]
  C --> D[Offline punctuation or offline TTS or alignment]
```

More end-to-end patterns: [feature-pipelines.md#stt-offline-patterns](feature-pipelines.md#stt-offline-patterns).


## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `OrchestrationProgress` | start of each segment and of each retry | single pass (`mode: 'off'`): once at start, once at the end; the one segment is the whole clip, so `currentSegmentDurationUs` is its audio duration (`elapsedMs` is the time taken). `currentSegmentStartUs` / `currentSegmentEndUs` give the segment position in the input audio |
| `onSegment` | `SttSegmentResult` | each part finishes | not for skipped or failed segments; single pass: once with the whole text |

Shapes: [Types](#types).

```ts
const result = await engine.transcribe(audio, textOut, {
  segmentation: { mode: 'auto' },
  onProgress: (p) =>
    console.log(p.currentSegment, p.totalSegments, p.currentSegmentStartUs),
});
```

Live overload uses `onSegment` only (no offline `onProgress`) — see [Live overload](#live-overload-offline-weights-live-consumption).

### `assertSttCustomConfig(customConfig)`

```ts
function assertSttCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertSttCustomConfig } from 'react-native-sherpa-onnx/stt';
assertSttCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `STT_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

## Types

### Core STT types (`react-native-sherpa-onnx/stt`)

| Type | Description |
| --- | --- |
| `SttModelType` | `'transducer' \| 'nemo_transducer' \| 'paraformer' \| 'whisper' \| 'sense_voice' \| …` (includes `'auto'`) |
| `SttConcreteModelType` | `SttModelType` excluding `'auto'` |
| `STT_MODEL_TYPES` | Readonly runtime list of model types |
| `STT_HOTWORDS_MODEL_TYPES` | Runtime list of hotword-capable types (`transducer`, `nemo_transducer`) |
| `sttSupportsHotwords(modelType)` | Runtime guard for hotword support |
| `SttDetectModelResult` | Return of `detectSttModel()` |
| `SttInitializeOptions` | Auto or custom init union for `createStt` |
| `SttInitializeOptionsBase` | Shared fields: `modelSource`, `numThreads?`, `provider?`, `debug?`, `hotwordsFile?`, `hotwordsScore?`, `modelingUnit?`, `bpeVocab?`, `modelOptions?`, `ruleFsts?`, … |
| `SttModelOptions` | Aggregate model-specific options (`whisper?`, `senseVoice?`, `canary?`, `funasrNano?`, `qwen3Asr?`, `cohereTranscribe?`) |
| `SttWhisperModelOptions` | `{ language?, task?, tailPaddings?, enableTokenTimestamps?, enableSegmentTimestamps? }` |
| `SttSenseVoiceModelOptions` | `{ language?, enableItn? }` |
| `SttCanaryModelOptions` | `{ srcLang?, tgtLang?, enablePunctuation? }` (`enablePunctuation`: punctuation and capitalization) |
| `SttFunAsrNanoModelOptions` | `{ systemPrompt?, userPrompt?, maxNewTokens?, temperature?, topP?, seed?, language?, enableItn?, hotwords? }`; parsed in shared native code, so `seed: 123456789` arrives intact on both platforms |
| `SttQwen3AsrModelOptions` | `{ hotwords?, maxTotalLen?, maxNewTokens?, temperature?, topP?, seed? }` |
| `SttCohereTranscribeModelOptions` | `{ language?, enablePunctuation?, enableItn? }` |
| `SttRuntimeConfig` | Arg to `setConfig()` — `decodingMethod?`, `maxActivePaths?`, `hotwordsFile?`, `hotwordsScore?`, `blankPenalty?`, `ruleFsts?`, `ruleFars?` |
| `SttTranscribeOptions` | Optional segmentation, `errorRecovery`, `maxRetriesPerSegment`, `onProgress`, `onSegment`, `linkMap`, `textSkipPlaceholder`, `signal` |
| `SttSegmentResult` | `onSegment` payload: `{ segmentIndex, segmentCount, startUs, endUs, durationUs, text, speechSegmentId?, textSegmentId?, tokens?, timestampsUs?, durationsUs?, lang?, emotion?, event? }`. The ids, token fields and lang / emotion / event are set for segmented runs; `textSegmentId` is the id the part gets in `textOut` and the link map once the run is done; `timestampsUs` count in µs from the start of the input |
| `SttTranscribeResult` | `{ status, totalSegments, completedSegments, skippedSegments, failedSegment?, processingTimeMs, linkMap? }` |
| `SttLivePipelineOptions` | Live-overload options: mandatory `segmentation.policy`, optional `onSegment` |
| `SttEngine` | `transcribe` (offline / live overload), `setConfig`, `destroy` |
| `SttErrorCode` | Error code object |
| `OrchestrationProgress` | Shared offline progress payload (`currentSegment`, `totalSegments`, `fraction`, `currentSegmentStartUs?`, `currentSegmentEndUs?`, …) |
| `OrchestrationErrorCode`, `isOrchestrationCancelledError` | Cancel error code (`ORCHESTRATION_CANCELLED`) and a guard for it |

Streaming-only types (`StreamingSttEngine`, `SttPipelineHandle`, `SttPipelineOptions`, `StreamingSttInitializeOptions`, `EndpointConfig`, …): [stt-streaming.md](stt-streaming.md#types).

### Related buffer types

| Type | Description |
| --- | --- |
| `OfflineAudioBufferIdSource` | Offline audio ref or handle passed to `transcribe` |
| `OfflineTextBufferIdSource` | Offline text ref or handle for output |

See [audiobuffer-offline.md](audiobuffer-offline.md) · [textbuffer-offline.md](textbuffer-offline.md).

### Additional exported types

- `SttAutoInitializeOptions`, `SttCustomInitializeOptions` — Auto-detect and explicit-file variants of `createStt` options.
- `SttSegmentationConfig` — Controls segmentation for offline transcription.
- `SttCustomConfig`, `SttCustomConfigByModelType`, `SttCustomPathKey` — Custom model file layout, its per-family mapping, and the available file field names.
- `SttTransducerCustomConfig`, `SttWhisperCustomConfig` — Custom path layouts for ONNX transducer and Whisper models.
- `SttQnnCustomPathKey` — QNN context-binary field names.
- `SttQnnSingleModelCustomConfig`, `SttQnnParaformerCustomConfig`, `SttQnnTransducerCustomConfig`, `SttQnnEncoderDecoderCustomConfig` — QNN custom layouts for single-model, Paraformer, transducer, and encoder/decoder packs, respectively.
- `OrchestrationCancelledError` — The `AbortError` recognized by `isOrchestrationCancelledError` with code `ORCHESTRATION_CANCELLED`.

---

## Error codes

| Code | Typical reason |
| --- | --- |
| `STT_INIT_FAILED` | Native init failed (model dir missing or not a directory, unresolved rule FST/FAR or BPE paths, the model did not load). `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `STT_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `STT_MODEL_NOT_OFFLINE` | Reported inside an `STT_INIT_FAILED` rejection: the transducer is a streaming model (its encoder metadata has `decode_chunk_len` or `cache_last_channel_dim1`, or it takes cache inputs). It cannot run in the offline recognizer; use `createStreamingStt`. Models whose detect result has `isStreaming: true` belong there. |
| `STT_CONFIG_FAILED` | `setConfig` failed (hotwords unsupported or invalid, rule FST/FAR paths could not be applied) |
| `STT_INVALID_ARGUMENT` | An init or `setConfig` option that is not usable (see `createStt`), among them a malformed `modelOptions` value, a `hotwordsFile` the model cannot use or that is not a valid hotwords file (the message starts with `STT_HOTWORDS_UNSUPPORTED` / `STT_HOTWORDS_FILE_INVALID`) and a `modelingUnit` that is unknown or needs a `bpeVocab` that is missing (`STT_MODELING_UNIT_INVALID` / `STT_BPE_VOCAB_REQUIRED`); custom model paths or `customConfig` values invalid; `transcribe()` overload mismatch; live overload started natively without `attachedSegmentationEngineId` / `segmentLiveBufferId`; an empty or missing `instanceId` on any call (both platforms; an unknown id is `STT_INSTANCE_NOT_FOUND`) |
| `STT_DETECT_FAILED` | `detectSttModel`: native model detection failed |
| `STT_INSTANCE_NOT_FOUND` | No usable engine for the instance id: never initialized, destroyed natively, or its re-init failed (the id stays registered without an engine); the same on both platforms and on every use (`transcribe`, `setConfig`, a live start). A method of an engine object after its own `destroy()` throws `STT_DESTROYED` in JS instead (no native call). |
| `STT_INSTANCE_BUSY` | A create of the same instance id already runs, or a running use of its engine did not end within the wait of a re-create: nothing was released or loaded, the engine is still usable. A destroy is never busy |
| `STT_DESTROYED` | The engine was used after `destroy()` |
| `STT_TRANSCRIBE_FAILED` | Native decode / recognizer failure |
| `STT_BUFFER_NOT_FOUND` | Invalid or released audio buffer id or offline text buffer id. Live overload: a live audio, text or segment buffer id is unknown or released |
| `STT_BUFFER_KIND_MISMATCH` | A live audio buffer was passed where an offline buffer is required, or a live-overload buffer is not the required kind |
| `STT_BUFFER_NOT_RECORDING` | Live overload: the live audio input or the live text output is not recording |
| `STT_PIPELINE_ALREADY_RUNNING` | Live overload: this engine already runs a live pipeline |
| `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` | Live overload called without `segmentation`, or without `attachedSegmentationEngineId` / `segmentLiveBufferId` |
| `SEGMENTATION_BUFFER_NOT_RECORDING` | Live overload with `segmentation.mode: 'auto'`: the live input is already finalized when the segmentation engine attaches |
| `STT_BUFFER_EMPTY` | The audio buffer has no samples |
| `AUDIO_BUFFER_INVALIDATED` | Live audio with segmentation: the input live audio buffer was moved into an offline buffer before the pipeline started; the start rejects and nothing runs (both platforms). `completed` rejects with it too when the input is released while it still records (the pipeline ends instead of waiting). |
| `STT_OUT_OF_MEMORY` | Not enough memory for offline processing. Prefer streaming STT for large inputs, or chunk offline work with the segmentation engine ([segmentation-engine.md](./segmentation-engine.md)). |
| `TEXT_ALREADY_POPULATED` | `textOut` already filled; use a new empty buffer |
| `AUDIO_BUFFER_SOURCE_MODIFIED` | The offline audio buffer maps a file that was changed in place |
| `ORCHESTRATION_CANCELLED` | `signal` aborted; `name` is `'AbortError'` |
| `ORCHESTRATION_CONSUMER_FAILED` | A consumer of the offline orchestration cannot write to its output buffer. |
| `ORCHESTRATION_INTERNAL_ERROR` | An unexpected internal failure of the offline orchestration. |
| `ORCHESTRATION_INVALID_ARGUMENT` | An orchestration option is invalid. |
| `ORCHESTRATION_INVALID_SEGMENT` | The orchestration received a segment of the wrong domain. |
| `ORCHESTRATION_INVALID_STATE` | The orchestration was used in the wrong state. |
| `ORCHESTRATION_TRANSFER_FAILED` | Moving the finished accumulator into the offline buffer failed. |
| `STT_DESTROY_FAILED` | The native release failed for the offline or streaming engine. On both platforms, a destroy that runs out of memory rejects with `STT_OUT_OF_MEMORY`. |

Text slice / validation errors are reported via the **textbuffer** pipeline; see **`PipelineTextErrorCode`** in [`src/textbuffer/types.ts`](../src/textbuffer/types.ts).

---

## Use case examples

<details>
<summary>Transcribe a file into an offline text buffer</summary>

Load a WAV, run offline STT into a text buffer, then read the transcript slice for UI or export.

```ts
import { createStt } from 'react-native-sherpa-onnx/stt';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyOfflineTextBuffer,
  getOfflineTextBufferTextSlice,
  getPipelineTextBufferInfo,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const engine = await createStt({
  modelSource: { kind: 'fs', path: '/path/to/whisper' },
  modelType: 'whisper',
});
const audio = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/clip.wav' });
const textOut = await createEmptyOfflineTextBuffer();

await engine.transcribe(audio, textOut);

const info = await getPipelineTextBufferInfo(textOut);
const transcript = await getOfflineTextBufferTextSlice(textOut, 0, info.length);
console.log(transcript);

await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audio);
await engine.destroy();
```

</details>

<details>
<summary>Segmented offline STT for long recordings</summary>

Pass an auto segmentation policy so long files are transcribed in committed spans — reduces peak memory versus one monolithic decode.

```ts
await engine.transcribe(audio, textOut, {
  segmentation: {
    mode: 'auto',
    policy: {
      evaluator: 'speech_energy_silence',
      silenceThresholdMs: 500,
      energyThresholdDb: -40,
      minSegmentMs: 1000,
      maxSegmentMs: 60_000,
    },
  },
  onProgress: (p) => console.log(p.fraction),
});
```

</details>

<details>
<summary>Handoff the transcript buffer into punctuation (no JS string round-trip)</summary>

Keep the STT `OfflineTextBuffer` id and feed it straight into offline punctuation — the punctuated buffer is ready for TTS without copying text in JS.

```ts
import { createPunctuation } from 'react-native-sherpa-onnx/punctuation';
import { createEmptyOfflineTextBuffer, releasePipelineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';

await engine.transcribe(audio, textOut);
const punct = await createPunctuation({
  modelSource: { kind: 'fs', path: '/path/to/punct-ct-transformer' },
});
const punctOut = await createEmptyOfflineTextBuffer();
await punct.punctuate(textOut, punctOut);
// punctOut is ready for createTts().synthesize(punctOut, audioOut)
await releasePipelineTextBuffer(punctOut);
await punct.destroy();
```

</details>

## Example app


| ![Offline STT: model list with Whisper Tiny initialized](./images/example/stt_1.png) | ![Offline STT: loaded buffer, auto segmentation and Transcribe Audio button](./images/example/stt_2.png) | ![Offline STT: transcription result with tokens and JSON export buttons](./images/example/stt_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Speech-to-Text (offline) screen — left: step 1, the model list with Whisper Tiny initialized; middle: step 2, the loaded audio buffer with auto segmentation settings and the Transcribe Audio button; right: step 3, the transcription result with the token, timestamp and duration sections and the JSON copy and export buttons.*


The monorepo example exposes **Speech-to-Text (offline)** (`example/src/screens/stt/STTScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#speech-to-text-offline).

---

## See also

- [Streaming STT](stt-streaming.md)
- [Pipeline audio buffers — offline](audiobuffer-offline.md) · [live / streaming](audiobuffer-streaming.md)
- [Pipeline text buffers — offline](textbuffer-offline.md)
- [Pipeline text buffers — live / streaming](textbuffer-streaming.md)
- [Alignment](alignment-offline.md)
- [Hotwords](hotwords.md)
- [Model Setup](model-setup.md)
- [Execution Providers](execution-providers.md)
- [Audio Conversion](audio-conversion.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
