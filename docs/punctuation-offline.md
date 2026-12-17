# Punctuation (offline)

## Introduction

**CT-Transformer** batch punctuation with a **pipeline-first** API. Reads populated plain text from an offline text buffer and writes punctuated text to a second buffer; for online CNN pipelines see [Punctuation (streaming)](punctuation-streaming.md). The offline engine also supports a [live overload](#live-overload-on-offline-punctuation-offline-weights-live-consumption) on `LiveTextBuffer` pairs.

Import path: **`react-native-sherpa-onnx/punctuation`**.

## Quick start

`textIn` is **populated**; `textOut` is **empty** before the call. Both are offline text buffers. Raw string ids are rejected early with **`TEXT_*`** or **`PUNCTUATION_*`** error codes as appropriate.

```ts
import {
  createPunctuation,
  detectPunctuationModel,
} from 'react-native-sherpa-onnx/punctuation';
import {
  createEmptyOfflineTextBuffer,
  createOfflineTextBufferFromText,
  getOfflineTextBufferTextSlice,
  getPipelineTextBufferInfo,
  releasePipelineTextBuffer,
  type OfflineTextBufferInfo,
} from 'react-native-sherpa-onnx/textbuffer';

// Same directory: FileSource for detect and for init.
const modelDirFs = { kind: 'fs' as const, path: '/absolute/path/to/sherpa-onnx-punct-ct-en' };
const modelPath = { kind: 'fs', path: '/absolute/path/to/sherpa-onnx-punct-ct-en' };

// Pre-flight: ensure the pack looks like a punctuation model and note ct vs cnn.
const det = await detectPunctuationModel(modelDirFs, { modelType: 'auto' });
if (!det.success) {
  throw new Error(det.error ?? 'Punctuation detection failed');
}

// Load the offline punctuation model (ct_transformer).
const punct = await createPunctuation({
  modelSource: modelPath,
  modelType: 'auto', // native init uses ct_transformer — never picks CNN for this engine
  numThreads: 2,
  provider: 'cpu',
  debug: false,
});

// Input buffer: un-punctuated plain text (e.g. from STT). Optional lang is copied to the output.
const textIn = await createOfflineTextBufferFromText('hello world how are you', { lang: 'en' });
// Output buffer: must be empty, single-write target for the punctuated hypothesis.
const textOut = await createEmptyOfflineTextBuffer();

try {
  // Reads full text + lang from textIn, runs addPunctuation, populates textOut.
  const { processingTimeMs } = await punct.punctuate(textIn, textOut);
  console.log('Punctuation inference time (ms):', processingTimeMs);

  const outInfo = (await getPipelineTextBufferInfo(
    textOut
  )) as OfflineTextBufferInfo;
  const punctText = await getOfflineTextBufferTextSlice(textOut, 0, outInfo.utf16Length);
  console.log(punctText); // e.g. "Hello, world! How are you?"

  // If you set lang on textIn, it is preserved on textOut for TTS/alignment consumers.
} finally {
  // Release text buffers; destroy releases the native engine (ct_transformer instance).
  await releasePipelineTextBuffer(textIn);
  await releasePipelineTextBuffer(textOut);
  await punct.destroy();
}
```

**`punctuateString` (optional):** same populate rules, but the plain string is **not** read from a buffer; the output buffer must still be **empty**. **`lang` on the output** is **empty** for this path (no `textIn` to copy from).

```ts
const textOut2 = await createEmptyOfflineTextBuffer();
try {
  await punct.punctuateString('test sentence here', textOut2);
} finally {
  await releasePipelineTextBuffer(textOut2);
}
```

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Text in** | [`OfflineTextBuffer`](textbuffer-offline.md) | Populated plain text; `lang` is pass-through from input |
| **Text out** | [`OfflineTextBuffer`](textbuffer-offline.md) | Empty buffer before the call; filled once with punctuated text |
| **Engine** | `PunctuationEngine` via `createPunctuation` | `punctuate` / `punctuateString`, `destroy` |

---

## Segmentation (Optional)

Large text in one `punctuate` call can increase memory pressure. Auto mode splits text into bounded chunks, punctuates each, and merges output in order — lower peak RAM with a small quality tradeoff at boundaries.

**Modes:** `'off'` (default — full text in one pass) | `'auto'` (policy-driven chunks). `'manual'` is not supported.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `text_synthetic_auto` | ✅ **Default** | Sentence / length splits; `maxLengthChars` default 500 |
| `text_punctuation_assisted` | ✅ | Needs `policy.punctuationInstanceId`; then same split as synthetic |
| Speech / frame evaluators | ❌ | Text-domain input only |

```ts
const result = await punct.punctuate(textIn, textOut, {
  segmentation: { mode: 'auto' },
  // policy defaults to text_synthetic_auto + maxLengthChars: 500
  errorRecovery: 'skip',
  maxRetriesPerSegment: 2,
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Memory planning: [memory-and-models.md](memory-and-models.md). Live path: [punctuation-streaming.md](punctuation-streaming.md#segmentation-optional).

### Cancel

Pass an `AbortSignal` as `signal`. It is checked before the call starts and before each segment and retry. A segment that is already running in native code finishes first, so a run stops at segment granularity; with `segmentation.mode: 'off'` only an abort before the start has an effect. On abort the promise rejects with an error whose `name` is `'AbortError'` and `code` is `'ORCHESTRATION_CANCELLED'` (check with `isOrchestrationCancelledError`), the SDK releases its temporary buffers and `textOut` stays empty. If the signal aborts while the last segment runs, the call still resolves.

```ts
const controller = new AbortController();
const run = punct.punctuate(textIn, textOut, {
  segmentation: { mode: 'auto' },
  signal: controller.signal,
});
// elsewhere: controller.abort();
```

## Models

| `modelType` | Required files (directory detect) | Custom-init keys |
| --- | --- | --- |
| `ct_transformer` | `tokens.json` + `model.int8.onnx` or `model.onnx` (no `bpe.vocab`) | `ct_transformer` |
| `cnn_bilstm` | `bpe.vocab` + `model*.onnx` | `cnn_bilstm`, `bpe_vocab` (streaming only — use [punctuation-streaming.md](punctuation-streaming.md)) |

### Official offline packs (verified)

Release tag [`punctuation-models`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/punctuation-models) currently ships **two** offline CT archives (same zh/en vocab, fp32 vs int8):

| Archive | Primary ONNX | Layout detect | ORT IO |
| --- | --- | --- | --- |
| `sherpa-onnx-punct-ct-transformer-zh-en-vocab272727-2024-04-12` | `model.onnx` (~281 MB) | `ct_transformer` | **2 inputs** (`inputs`, `text_lengths`), **1 output** (`logits` rank-3, last dim = 6) |
| `…-2024-04-12-int8` | `model.int8.onnx` (~72 MB) | `ct_transformer` | same **2 / 1** signature |

ONNX custom metadata required by upstream `OfflineCtTransformerModel`: `tokens`, `vocab_size`, `punctuations`, `unk_symbol` (tokens are also mirrored as `tokens.json` in the official tarballs for layout detection).

**Guards:** Offline CT has **path/layout validation only** at detect — there is **no** ORT IO preflight for CT (unlike online CNN-BiLSTM). Opening a ~72–281 MB session on every library/detect scan would be too expensive; upstream loads the graph once at `createPunctuation` and reads the same metadata. The online ORT guard (**3 inputs / ≥2 outputs**) must **not** be applied to CT packs — they correctly fail that check and are selected via the `tokens.json` branch instead.

If an offline ORT preflight were added later (e.g. only at engine init), it should match the verified release: `inputCount == 2`, `outputCount >= 1`, output 0 rank-3 with last dim `> 0`, plus the four metadata keys above — **not** the online 3/≥2 rule.

Validate category: **`punctuation`**. Overview: [README — Punctuation](../README.md#supported-model-types) · detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Punctuation`). `detectPunctuationModel` with `auto` may detect either family; **`createPunctuation`** accepts **`ct_transformer`** only.

```ts
import { createPunctuation } from 'react-native-sherpa-onnx/punctuation';

const engine = await createPunctuation({
  initMode: 'custom',
  modelType: 'ct_transformer',
  customConfig: {
    ct_transformer: { kind: 'fs', path: '/data/models/ct-punct.onnx' },
  },
});
```

## API reference

Signatures are exported from **`react-native-sherpa-onnx/punctuation`**. Types are defined in **`src/punctuation/types.ts`**; detection types mirror **`src/punctuation/detect.ts`**.

### `detectPunctuationModel(source, options?)`

File-based detection **without** initializing the engine. Use before `createPunctuation` to confirm pack layout and model family (ct vs cnn). Unified cross-feature detection: [model-detect.md](model-detect.md).

`modelType` takes `PunctuationModelType | StreamingPunctuationConcreteModelType` (`'ct_transformer' | 'cnn_bilstm' | 'auto'`).

```ts
function detectPunctuationModel(
  source: FileSource,
  options?: {
    modelType?: PunctuationModelType | StreamingPunctuationConcreteModelType;
    assetName?: string;
  }
): Promise<PunctuationDetectModelResult>;
```

```ts
const pre = await detectPunctuationModel(
  { kind: 'fs', path: '/data/models/punct-pack' },
  { modelType: 'auto' }
);
if (pre.success) {
  console.log(pre.modelType, pre.paths?.ct_transformer);
}
```

### `createPunctuation(options)`

Creates an `PunctuationEngine`. Init modes: **`auto`** (default — `modelSource` + optional `modelType` / `quantization`) or **`custom`** (`initMode: 'custom'`, `modelType: 'ct_transformer'`, `customConfig: { ct_transformer }`). Shared tuning: `numThreads`, `provider`, `debug`.

If native init rejects (e.g. CNN-only pack), the promise rejects with a **`PUNCTUATION_*`** or detection-related code.

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |

An option value that is not usable rejects with `PUNCTUATION_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, or a value of the wrong type. So does a `modelType` other than `ct_transformer` (or `'auto'`), a custom init without `modelType` or `customConfig` (or with required paths missing in it), and an `initMode` other than `'auto'` / `'custom'`. With `initMode: 'auto'`, `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `PUNCTUATION_INIT_FAILED`, `PUNCTUATION_PROVIDER_FAILED` or `PUNCTUATION_OUT_OF_MEMORY`.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `PUNCTUATION_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `PUNCTUATION_INSTANCE_BUSY`. Model loads of one engine registry run one at a time (one load lock per registry, which bounds the peak memory of parallel inits); the offline and the streaming engines of a feature are separate registries with a lock each, so an offline and a streaming init can load side by side.

**Re-init and destroy while a run is going on.** A punctuation run (`punctuate`) has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A re-init waits for it, a destroy does not ([engine lifecycle](engine-lifecycle.md#destroy)).

```ts
function createPunctuation(
  options: PunctuationInitializeOptions
): Promise<PunctuationEngine>;
```

```ts
const engine = await createPunctuation({
  modelSource: { kind: 'fs', path: '/abs/path/to/ct-punctuation-model' },
  modelType: 'auto',
  numThreads: 1,
  provider: 'cpu',
});
```

### `engine.punctuate(textIn, textOut, options?)`

Reads full text + `lang` from populated `textIn`, runs CT-Transformer punctuation, populates empty `textOut`. Both must be `OfflineTextBuffer` (`txt_off_*`).

```ts
punctuate(
  textIn: OfflineTextBufferIdSource,
  textOut: OfflineTextBufferIdSource,
  options?: PunctuateOptions
): Promise<PunctuateResult>;
```

```ts
const inBuf = /* populated OfflineTextBufferRef */;
const outBuf = await createEmptyOfflineTextBuffer();
const { processingTimeMs } = await engine.punctuate(inBuf, outBuf);
```

`options.textInputNormalization` (default `'none'`): CT-Transformer looks every token up in lowercase itself and writes your original tokens to its output, so mixed-case and ALL-CAPS input keep their casing and no lowercasing is needed. The model does not capitalize sentence starts. Pass `'lower'` to lowercase the input first, for example to turn ALL-CAPS ASR text into lowercase output.

### `engine.punctuateString(plain, textOut, options?)`

Populates `textOut` from a raw string. `textOut` must be **empty** before the call. `lang` on the output stays **empty** (no `textIn` to copy from).

```ts
punctuateString(
  plain: string,
  textOut: OfflineTextBufferRef,
  options?: PunctuateOptions
): Promise<PunctuateResult>;
```

```ts
const out = await createEmptyOfflineTextBuffer();
await engine.punctuateString('unpunctuated input here', out);
```

### Text input normalization helpers

Exported from `react-native-sherpa-onnx/punctuation`. They apply the same casing rules the engines use, so app code can predict or pre-apply them.

#### `DEFAULT_OFFLINE_TEXT_INPUT_NORMALIZATION` / `DEFAULT_STREAMING_TEXT_INPUT_NORMALIZATION`

```ts
const DEFAULT_OFFLINE_TEXT_INPUT_NORMALIZATION: TextInputNormalization; // 'none'
const DEFAULT_STREAMING_TEXT_INPUT_NORMALIZATION: TextInputNormalization; // 'lower'
```

Constants for the default mode of each model family: offline CT-Transformer keeps the input casing, streaming CNN-BiLSTM lowercases.

#### `PunctuationModelFamily`

```ts
type PunctuationModelFamily = 'offline' | 'streaming';
```

Selects which default applies in the helpers below.

#### `defaultTextInputNormalization(family)`

```ts
defaultTextInputNormalization(family: PunctuationModelFamily): TextInputNormalization;
```

```ts
defaultTextInputNormalization('streaming'); // 'lower'
```

Returns the default mode of a model family.

#### `resolveTextInputNormalization(family, value?)`

```ts
resolveTextInputNormalization(
  family: PunctuationModelFamily,
  value?: TextInputNormalization | null
): TextInputNormalization;
```

```ts
resolveTextInputNormalization('offline', undefined); // 'none'
resolveTextInputNormalization('offline', 'lower'); // 'lower'
```

Returns `value` when it is `'none'` or `'lower'`, otherwise the family default.

#### `normalizePunctuationInputText(text, mode)`

```ts
normalizePunctuationInputText(text: string, mode: TextInputNormalization): string;
```

```ts
normalizePunctuationInputText('HELLO WORLD', 'lower'); // 'hello world'
```

Lowercases `text` for `'lower'` and returns it unchanged for `'none'`. `mode` is required; resolve it first with `resolveTextInputNormalization`.

### `engine.instanceId`

```ts
readonly instanceId: string;
```

```ts
console.log(engine.instanceId); // e.g. punc_off_1
```

### `engine.destroy()`

Releases the native CT-Transformer instance. A destroy never waits and is never busy: the id is gone at once (a native call on it rejects with `PUNCTUATION_INSTANCE_NOT_FOUND`; a method of the destroyed engine object throws `PUNCTUATION_DESTROYED` in JS), the live pipeline of the engine ends as `stopped`, a run that is already going finishes on its engine, and the engine is released when the last such run ends. Destroying an unknown id resolves.

```ts
destroy(): Promise<void>;
```

```ts
await engine.destroy();
```

---

## Live overload on offline punctuation (offline weights, live consumption)

> Mandatory `segmentation.policy`. Commit-only — no partials.

The offline punctuation engine can drive a live pipeline directly. This is useful when you want to punctuate a live stream of text (e.g. from an STT live buffer) using a high-quality CT-Transformer model without the latency/BPE-size constraints of streaming CNN models. A second live start on the same engine stops the running pipeline, whose `completed` resolves with `reason: 'stopped'`, and then starts. `completed` resolves with `reason: 'outputFinalized'` when the live text output is finalized while the pipeline runs.

```ts
const punct = await createPunctuation({
  modelSource: { kind: 'fs', path: '/absolute/path/to/sherpa-onnx-punct-ct-en' },
});

const handle = await punct.punctuate(liveTextIn, liveTextOut, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'text_synthetic_auto', maxLengthChars: 500 },
  },
});

// handle.stop() / .flush() / .completed as usual
const completion = await handle.completed;
console.log(`Punctuated ${completion.unitsRead} characters`);
```

| Aspect | Live overload (`createPunctuation`) | Streaming engine (`createStreamingPunctuation`) |
| --- | --- | --- |
| Weights | CT-Transformer (Higher quality) | CNN-BiLSTM (Lower quality) |
| Latency | Per-segment (higher) | Per-token (lower) |
| Context | Global (per segment) | Local (sliding window) |

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| App text input | `OfflineTextBuffer` (`txt_off_*`) | Plain text source via `createOfflineTextBufferFromText(...)`. |
| Offline STT output | `OfflineTextBuffer` (`txt_off_*`) | Typical punctuation-restoration path for transcripts. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Punctuated batch output | `OfflineTextBuffer` (`txt_off_*`) | `textOut` must be empty before `punctuate(...)`. |
| Offline TTS | `OfflineTextBuffer` (`txt_off_*`) | Improves speech quality/readability. |
| Offline alignment | `OfflineTextBuffer` (`txt_off_*`) | Better sentence/word boundaries for subtitle generation. |

```mermaid
flowchart LR
  A[OfflineTextBuffer plain] --> B[createPunctuation().punctuate]
  B --> C[OfflineTextBuffer punctuated]
  C --> D[Offline TTS or alignment]
```

More end-to-end patterns: [feature-pipelines.md#punctuation-offline-patterns](feature-pipelines.md#punctuation-offline-patterns).

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `OrchestrationProgress` | start of each segment and of each retry | segmented only (`mode: 'auto'`); single-pass: none. Text input: `currentSegmentDurationUs` is `0`, no `currentSegmentStartUs` / `currentSegmentEndUs` |

Shapes: [Types](#types).

```ts
await engine.punctuate(textIn, textOut, {
  segmentation: { mode: 'auto' },
  onProgress: (p) => console.log(p.currentSegment, p.totalSegments),
});
```

Live overload uses `onSegment` only (no offline `onProgress`) — see [Live overload](#live-overload-on-offline-punctuation-offline-weights-live-consumption).

### `assertPunctuationCustomConfig(customConfig)`

```ts
function assertPunctuationCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertPunctuationCustomConfig } from 'react-native-sherpa-onnx/punctuation';
assertPunctuationCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `PUNCTUATION_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

## Types

### Core punctuation types (`react-native-sherpa-onnx/punctuation`)

With segmented punctuation, `overlapChars` supplies up to that many UTF-16 units from the previous segment as context. The pipeline strips the matching output prefix, allowing for casing, spacing and inserted punctuation, before it joins the segments. If the preceding output has no final punctuation, the pipeline keeps a boundary mark inserted by the next pass. If the model rewrites the context, the pipeline removes an exact repeat of the preceding output only when the remaining words match the new input. If the context still cannot be matched, it warns and keeps the full output to avoid cutting new text.

| Type | Description |
| --- | --- |
| `PunctuationModelType` | `'ct_transformer' \| 'auto'` |
| `PunctuationConcreteModelType` | `'ct_transformer'` |
| `PUNCTUATION_MODEL_TYPES` | every `PunctuationModelType` value |
| `PunctuationInitializeOptionsShared` | Shared init fields: `numThreads?`, `provider?`, `debug?` |
| `PunctuationAutoInitializeOptions` | Auto init: `modelSource`, `quantization?`, `modelType?` + shared |
| `PunctuationCustomInitializeOptions` | Custom init: `initMode: 'custom'`, `modelType: 'ct_transformer'`, `customConfig` + shared |
| `PunctuationInitializeOptions` | Union of auto and custom init options |
| `PunctuationDetectModelResult` | Return of `detectPunctuationModel()` — shared detection base |
| `PunctuateResult` | `{ processingTimeMs, status?, totalSegments?, completedSegments?, skippedSegments?, failedSegment? }` |
| `PunctuateOptions` | `textInputNormalization?`, `segmentation?`, `errorRecovery?`, `maxRetriesPerSegment?`, `retryExhaustedFallback?`, `onProgress?`, `overlapChars?`, `textSkipPlaceholder?`, `linkMap?`, `signal?` |
| `OrchestrationErrorCode`, `isOrchestrationCancelledError` | Cancel error code (`ORCHESTRATION_CANCELLED`) and a guard for it |
| `PunctuationLivePipelineOptions` | Live overload options — mandatory segmentation, optional `textInputNormalization?`, `onSegment?` |
| `PunctuationEngine` | `punctuate` (offline / live overload), `punctuateString`, `destroy`; readonly `instanceId` |
| `PunctuationCustomConfig` | Custom init path map: `{ ct_transformer: FileSource }` |
| `PunctuationErrorCode` | Error code enum for punctuation operations |
| `TextInputNormalization` | `'lower' \| 'none'` — input casing normalization before inference (offline default `'none'`) |

Streaming types (`StreamingPunctuationEngine`, `StreamingPunctuationInitializeOptions`, `PunctuationPipelineHandle`, `StreamingPunctuationModelType`): [punctuation-streaming.md](punctuation-streaming.md#types).

### Related buffer types

| Type | Description |
| --- | --- |
| `OfflineTextBufferIdSource` | Offline text ref or handle passed to `punctuate` |
| `OfflineTextBufferRef` | `{ info, bufferId }` returned by `createOfflineTextBufferFromText` |

See [textbuffer-offline.md](textbuffer-offline.md).

### Additional exported types

- `PunctuationCustomPathKey` — File field names for explicit offline punctuation initialization.
- `OrchestrationCancelledError` — The `AbortError` recognized by `isOrchestrationCancelledError` with code `ORCHESTRATION_CANCELLED`.

---

## Error codes

| Error code | Explanation |
| --- | --- |
| `PUNCTUATION_DETECT_FAILED` | `detectPunctuationModel` failed (null result, exception, or unusable layout for detection). |
| `PUNCTUATION_INIT_FAILED` | `createPunctuation` failed: the model could not be found, detected (not a CT layout) or loaded. `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `PUNCTUATION_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `PUNCTUATION_OUT_OF_MEMORY` | A native allocation failed (`std::bad_alloc`) while loading the model or punctuating. The message keeps the native text. |
| `PUNCTUATION_FAILED` | Punctuation **inference** or unexpected runtime failure (e.g. `addPunctuation` threw on native). |
| `PUNCTUATION_INSTANCE_NOT_FOUND` | No usable engine for the `instanceId`: never initialized, destroyed natively, or its re-init failed. A method of an engine object after its own `destroy()` throws `PUNCTUATION_DESTROYED` in JS instead (no native call). |
| `PUNCTUATION_INSTANCE_BUSY` | An init of the same instance id already runs, or a running use of its engine (or the release of a destroyed instance's engine) did not end within 10 s, for an init of any kind, a first one too; the engine is unchanged and still usable, try again later. A destroy is never busy. |
| `PUNCTUATION_INVALID_ARGUMENT` | A blank `instanceId`, an init option that is not usable (wrong type, not whole, not finite, unknown `modelType` or `initMode`, required custom paths missing), or a live/offline overload mismatch. |
| `TEXT_BUFFER_NOT_FOUND` | `textIn` or `textOut` id is missing from the text registry. |
| `PUNCTUATION_BUFFER_NOT_FOUND` | Live overload: a live text or segment buffer id is unknown or released. |
| `PUNCTUATION_BUFFER_KIND_MISMATCH` | Live overload: a buffer is not the required kind. |
| `PUNCTUATION_BUFFER_NOT_RECORDING` | Live overload or streaming start: the live text input or output is not recording. |
| `PUNCTUATION_PIPELINE_ALREADY_RUNNING` | Live overload or streaming start: a running pipeline of this engine did not stop in time to be replaced (the new start does not run). |
| `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` | Live overload called without `segmentation`, or without `attachedSegmentationEngineId` / `segmentLiveBufferId`. |
| `SEGMENTATION_BUFFER_NOT_RECORDING` | Live overload with `segmentation.mode: 'auto'`: the live input is already finalized when the segmentation engine attaches. |
| `TEXT_BUFFER_KIND_MISMATCH` | Not an **offline** buffer id (`txt_off_*` required). |
| `TEXT_BUFFER_EMPTY` | `textIn` is not populated (input must have text). |
| `TEXT_ALREADY_POPULATED` | `textOut` was already populated; output must be **empty**. |
| `ORCHESTRATION_CANCELLED` | `signal` aborted; `name` is `'AbortError'`. |
| `FILEIO_*` | File / URI resolution for **`FileSource`** before or during model init. |
| `PUNCTUATION_DESTROY_FAILED` | The native release failed unexpectedly. On both platforms, a destroy that runs out of memory rejects with `PUNCTUATION_OUT_OF_MEMORY`. |
| `PUNCTUATION_INTERNAL_ERROR` | A segmented run produced a text output that is not an offline buffer. |

---

## Use case examples

<details>
<summary>Punctuate STT output before TTS</summary>

Take a plain transcript buffer from STT, punctuate into a fresh text buffer, then synthesize speech from the punctuated text.

```ts
import { createPunctuation } from 'react-native-sherpa-onnx/punctuation';
import { createTts } from 'react-native-sherpa-onnx/tts';
import {
  createOfflineTextBufferFromText,
  createEmptyOfflineTextBuffer,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import { createEmptyOfflineAudioBuffer, releasePipelineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';

const punct = await createPunctuation({
  modelSource: { kind: 'fs', path: '/path/to/punct-ct-transformer' },
});
const textIn = await createOfflineTextBufferFromText('hello how are you today');
const textOut = await createEmptyOfflineTextBuffer();
await punct.punctuate(textIn, textOut);

const tts = await createTts({ modelSource: { kind: 'fs', path: '/path/to/tts' }, modelType: 'auto' });
const audioOut = await createEmptyOfflineAudioBuffer(await tts.getSampleRate());
await tts.synthesize(textOut, audioOut);

await releasePipelineAudioBuffer(audioOut);
await releasePipelineTextBuffer(textOut);
await releasePipelineTextBuffer(textIn);
await tts.destroy();
await punct.destroy();
```

</details>

<details>
<summary>Punctuate a long transcript with segmentation</summary>

Enable auto text segmentation so long transcripts punctuate in bounded chunks with progress callbacks.

```ts
await punct.punctuate(textIn, textOut, {
  segmentation: { mode: 'auto' },
  onProgress: (p) => console.log(p.currentSegment, p.totalSegments),
});
```

</details>

<details>
<summary>Reuse an existing offline text buffer id</summary>

When STT already wrote into `textIn`, pass that buffer directly to `punctuate` — no JS string copy required.

```ts
// textIn = OfflineTextBuffer already populated by engine.transcribe(...)
const textOut = await createEmptyOfflineTextBuffer();
await punct.punctuate(textIn, textOut);
```

</details>

## Example app


| ![Offline punctuation: CT-Transformer model choice and engine options](./images/example/punctuation_offline_1.png) | ![Offline punctuation: input text, auto segmentation and Punctuate button](./images/example/punctuation_offline_2.png) | ![Offline punctuation: punctuated output text with segmentation off](./images/example/punctuation_offline_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Punctuation (offline) screen — left: the model choice and the engine options with Initialize engine; middle: the input text buffer and the Run section with auto segmentation settings; right: the punctuated output buffer after a run with segmentation off.*


The monorepo example exposes **Punctuation (offline)** (`example/src/screens/punctuation/PunctuationScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#punctuation-offline).

---

## See also

- [Text buffers — offline](textbuffer-offline.md)
- [STT offline](stt-offline.md) (typical **source** of plain `textIn`)
- [TTS offline](tts-offline.md) (consumes punctuated + `lang` pass-through)
- [Punctuation (streaming)](punctuation-streaming.md)
- [Alignment](alignment-offline.md)
- [Model setup](model-setup.md)
- [Download manager](download-manager.md)
- [Execution providers](execution-providers.md)
- [Speech enhancement (offline)](enhancement-offline.md) (analogous buffer-based offline pattern for audio)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
