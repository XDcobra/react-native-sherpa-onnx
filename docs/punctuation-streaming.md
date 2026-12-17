# Punctuation (streaming)

## Introduction

On-device streaming punctuation with a **pipeline-first** API. A native worker reads committed text segments from a live input buffer and writes punctuated segments to a live output buffer; for batch offline punctuation see [Punctuation (offline)](punctuation-offline.md).

Import path: **`react-native-sherpa-onnx/punctuation`**.

## Streaming pipeline system

`punctuate` starts a **native worker** that reads **committed text segments** from the live **input** buffer and writes punctuated segments to the live **output** buffer (not the raw partial window). Shared **`stop` / `flush` / `reset` / `getStatus` / `completed`** semantics are in **[Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)**; punctuation additionally requires a **post-input-finalize `flush()`** barrier — see Quick start and **`pipeline.flush()`** below.

## Quick start

```ts
import {
  createStreamingPunctuation,
  detectPunctuationModel,
} from 'react-native-sherpa-onnx/punctuation';
import {
  createEmptyLiveTextBuffer,
  appendLiveTextSegment,
  finalizeLiveTextBuffer,
  getLiveTextBufferSegmentCount,
  getLiveTextBufferSegments,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const modelDir = '/path/to/punctuation-online-pack';
const det = await detectPunctuationModel({ kind: 'fs', path: modelDir }, { modelType: 'auto' });
if (!det.success || det.modelType !== 'cnn_bilstm' || !det.isStreaming) {
  throw new Error(det.error ?? 'Expected online cnn_bilstm punctuation model');
}

const engine = await createStreamingPunctuation({
  modelSource: { kind: 'fs', path: modelDir },
  modelType: 'auto',
  numThreads: 2,
  provider: 'cpu',
});

const textIn = await createEmptyLiveTextBuffer({ maxSegments: 2048 });
const textOut = await createEmptyLiveTextBuffer({ maxSegments: 2048 });

const pipeline = await engine.punctuate(textIn, textOut, {
  segmentation: { mode: 'off' },
});

await appendLiveTextSegment(textIn, 'hello world how are you');
await appendLiveTextSegment(textIn, 'this is a second sentence');
await finalizeLiveTextBuffer(textIn);

await pipeline.flush();
await pipeline.stop();
await pipeline.completed;

const outCount = await getLiveTextBufferSegmentCount(textOut);
const outSegments =
  outCount > 0 ? await getLiveTextBufferSegments(textOut, 0, outCount) : [];
console.log(outSegments.map((s) => s.text).join(' '));

await engine.destroy();
await releasePipelineTextBuffer(textIn);
await releasePipelineTextBuffer(textOut);
```

After the live input is finalized, call **`pipeline.flush()`** (then **`stop()`** and **`completed`** as in the snippet). The native worker treats the post-finalize **`flush()`** as the barrier that allows it to finish draining tail segments before shutting down.

**Order (recommended):** `finalizeLiveTextBuffer(textIn)` (live **text** buffer, no more writes / optional last partial → segment) → **`pipeline.flush()`** (pipeline **handle**, drain segment log through the model) → **`pipeline.stop()`** → **`pipeline.completed`**. That is **not** the same as "flush before finalize": if you `flush()` while the input is still `recording`, more segments can still arrive afterward (e.g. last segment at finalize), so **`finalize` first** is the stable cut.

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Text in** | [`LiveTextBuffer`](textbuffer-streaming.md) | Committed text segments from upstream (e.g. live STT) |
| **Text out** | [`LiveTextBuffer`](textbuffer-streaming.md) | Punctuated committed segments |
| **Engine** | `StreamingPunctuationEngine` via `createStreamingPunctuation` | `punctuate(textIn, textOut)` returns `PunctuationPipelineHandle` |
| **Pipeline handle** | `PunctuationPipelineHandle` | `stop` / `flush` / `reset` / `getStatus` / `completed` |

---

## Segmentation (Optional)

Streaming punctuation can attach segmentation to a live text stream. Useful for policy-driven commit boundaries or manual segment control around an active pipeline.

**Modes:** `'off'` (default — consume committed segments as-is) | `'auto'` (policy-driven boundaries) | `'manual'` (external boundary control).

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `text_punctuation_assisted` | ✅ **Default** | Sentence boundary + length; `maxLengthChars: 500` |
| `text_synthetic_auto` | ✅ | Synthetic sentence / length splits |
| Speech / frame evaluators | ❌ | Text-domain input only |

```ts
const pipeline = await engine.punctuate(textIn, textOut, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'text_punctuation_assisted', maxLengthChars: 500 },
  },
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Offline path: [punctuation-offline.md](punctuation-offline.md#segmentation-optional).

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `cnn_bilstm` | `*.onnx`, `bpe_vocab` | `cnn_bilstm`, `bpe_vocab` |

Validate category: **`punctuation`**. Streaming requires online `cnn_bilstm` (`det.isStreaming`); offline `ct_transformer` is not valid here. The online ORT preflight expects **3 inputs** and **≥2 outputs** (official `sherpa-onnx-online-punct-*` graphs expose 3 outputs including an unused `mask`; upstream only consumes case/punct logits). Detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Punctuation`).

```ts
import { createStreamingPunctuation } from 'react-native-sherpa-onnx/punctuation';

const engine = await createStreamingPunctuation({
  initMode: 'custom',
  modelType: 'cnn_bilstm',
  customConfig: {
    cnn_bilstm: { kind: 'fs', path: '/data/models/cnn.onnx' },
    bpe_vocab: { kind: 'fs', path: '/data/models/bpe.vocab' },
  },
});
```

## API reference

Signatures are exported from `react-native-sherpa-onnx/punctuation`.

### `detectPunctuationModel(source, options?)`

Shared with offline. File-based detection **without** initializing the engine. Require `det.modelType === 'cnn_bilstm' && det.isStreaming` for streaming use. Unified cross-feature detection: [model-detect.md](model-detect.md).

```ts
function detectPunctuationModel(
  source: FileSource,
  options?: { modelType?: 'ct_transformer' | 'cnn_bilstm' | 'auto'; assetName?: string }
): Promise<PunctuationDetectModelResult>;
```

```ts
const det = await detectPunctuationModel({ kind: 'fs', path: '/path/to/punctuation-model' });
console.log(det.success, det.modelType, det.isStreaming);
```

### `createStreamingPunctuation(options)`

Creates a `StreamingPunctuationEngine`. Init modes: **`auto`** (default — `modelSource` + optional `modelType` / `quantization`) or **`custom`** (`initMode: 'custom'`, `modelType: 'cnn_bilstm'`, `customConfig: { cnn_bilstm, bpe_vocab }`). Shared tuning: `numThreads`, `provider`, `debug`.

```ts
function createStreamingPunctuation(
  options: StreamingPunctuationInitializeOptions
): Promise<StreamingPunctuationEngine>;
```

```ts
const engine = await createStreamingPunctuation({
  modelSource: { kind: 'fs', path: '/path/to/punctuation-online-pack' },
  modelType: 'auto',
});
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |

An option value that is not usable rejects with `PUNCTUATION_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, or a value of the wrong type. So does a `modelType` other than `cnn_bilstm` (or `'auto'`), a custom init without `modelType` or `customConfig` (or with required paths missing in it), and an `initMode` other than `'auto'` / `'custom'`. With `initMode: 'auto'`, `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `PUNCTUATION_INIT_FAILED`, `PUNCTUATION_PROVIDER_FAILED` or `PUNCTUATION_OUT_OF_MEMORY`.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `PUNCTUATION_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `PUNCTUATION_INSTANCE_BUSY`. Model loads of one engine registry run one at a time (one load lock per registry, which bounds the peak memory of parallel inits); the offline and the streaming engines of a feature are separate registries with a lock each, so an offline and a streaming init can load side by side.

**Re-init and destroy while a run is going on.** A stream call (`feed`, `flush`, `reset`) has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A re-init waits for it, a destroy does not ([engine lifecycle](engine-lifecycle.md#destroy)).

### `engine.punctuate(textIn, textOut, options?)`

Starts a native worker that reads committed text segments from `textIn` and writes punctuated segments to `textOut`. Both must be live text buffers (`txt_live_*`) that are still recording. A buffer that is not a live text buffer rejects with `PUNCTUATION_INVALID_ARGUMENT` before the native start (`PUNCTUATION_BUFFER_KIND_MISMATCH` is the native start's answer for an id of another kind and only shows through direct native calls). A second `punctuate` on the same engine stops the running pipeline, whose `completed` resolves with `reason: 'stopped'`, and then starts.

```ts
punctuate(
  textIn: LiveTextBufferIdSource,
  textOut: LiveTextBufferIdSource,
  options?: StreamingPunctuationOptions
): Promise<PunctuationPipelineHandle>;
```

```ts
const pipeline = await engine.punctuate(textIn, textOut, {
  segmentation: { mode: 'off' },
});
```

Notes:
- `segmentation.mode: 'auto'` attaches the segmentation engine to input text.
- `textInputNormalization` (default `'lower'`): lowercases each input segment before inference, because CNN-BiLSTM is trained on lowercase text. Use `'none'` to keep the input casing (not recommended for ALL-CAPS ASR). Offline CT-Transformer defaults to `'none'` instead, see [punctuation-offline.md](punctuation-offline.md), which also documents the exported normalization helpers (`resolveTextInputNormalization`, `normalizePunctuationInputText`, ...).
- `text_punctuation_assisted` segmentation commits at the **first** sentence boundary in punctuated text (not the last), so partial buffers are not re-committed wholesale on every STT update once punctuation inserts `.?!`.
- **Do not** attach `text_punctuation_assisted` to a live buffer that already receives upstream `commitSegment` rows (e.g. pipelined `stt → punctuation`). Use `segmentation: { mode: 'off' }` and let the punctuation worker drain upstream segments only.
- **Sentence ends.** The worker punctuates one segment at a time, and the CNN-BiLSTM model rarely marks the last word of what it gets ("… go running", "… yesterday,"). With `mode: 'auto'` the worker therefore closes every segment the engine cut at a sentence boundary and the tail it flushes when the input is finalized (or the engine is flushed): a trailing comma becomes a full stop, a missing mark becomes one, and `.?!` stays as is. Segments cut at `maxLengthChars` keep the model output. With `mode: 'off'` (e.g. `stt → punctuation`, one segment per STT endpoint) nothing is closed, because an endpoint is a pause, not necessarily a sentence end.

### `engine.destroy()`

Releases the native online punctuation instance. A destroy never waits and is never busy: the id is gone at once (a native call on it rejects with `PUNCTUATION_INSTANCE_NOT_FOUND`; a method of the destroyed engine object throws `PUNCTUATION_DESTROYED` in JS), the streaming pipeline of the engine ends as `stopped`, a chunk that is already being punctuated finishes on its engine, and the engine is released when it ends. Destroying an unknown id resolves.

```ts
destroy(): Promise<void>;
```

```ts
await engine.destroy();
```

### `pipeline.stop()`

**Hard teardown** of the punctuation worker. Use when cancelling or before releasing buffers if the worker might still be running.

```ts
stop(): Promise<void>;
```

### `pipeline.flush()`

**Drain barrier on the segment log:** drains any **unread committed segments** on the live **input**, runs **`addPunctuation`**, and commits results to **`textOut`**. After the live **input** is **`finalizeLiveTextBuffer`**, you **must** call **`flush()`** (then **`stop()`** / **`completed`**) so the worker can finish.

**Contract:** after **`finalizeLiveTextBuffer`** on the live **input** text buffer, call **`pipeline.flush()`** so the worker can drain any tail segments and exit. Then **`pipeline.stop()`** and **`await pipeline.completed`**. Omitting **`flush()`** after a finished input leaves the worker running until **`stop()`**.

On iOS, wait for **`flush()`** to resolve before calling **`stop()`** if you need all remaining text. A concurrent stop can end the flush between segments or skip a queued flush, and the flush promise still resolves.

```ts
flush(): Promise<void>;
```

### `pipeline.reset()`

Clears **online punctuation** internal stream state where supported; pipeline may **continue running**. Prefer **`stop()`** for full teardown.

```ts
reset(): Promise<void>;
```

### `pipeline.getStatus()`

```ts
getStatus(): Promise<StreamingPipelineStatus>;
```

```ts
const status = await pipeline.getStatus();
console.log(status.isRunning, status.chunksProcessed, status.unitsRead, status.unitsWritten);
```

### `pipeline.completed`

Resolves with `reason: 'outputFinalized'` when `textOut` is finalized while the pipeline runs.

Await after **`flush()`** / **`stop()`** in the recommended order so teardown and buffer release do not race.

```ts
readonly completed: Promise<StreamingPipelineCompletion>;
```

---

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| App text commits | `LiveTextBuffer` (`txt_live_*`) | Incremental input segments for online punctuation. |
| Streaming STT output | `LiveTextBuffer` (`txt_live_*`) | Common chain: STT first, punctuation second. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Punctuated live output | `LiveTextBuffer` (`txt_live_*`) | Produced while pipeline is running. |
| Streaming TTS | `LiveTextBuffer` (`txt_live_*`) | Feed punctuated segments directly into streaming synthesis. |
| Transcript UI/export | `LiveTextBuffer` (`txt_live_*`) | Render committed punctuated segments in near real time. |

```mermaid
flowchart LR
  A[LiveTextBuffer plain] --> B[createStreamingPunctuation().punctuate]
  B --> C[LiveTextBuffer punctuated]
  C --> D[Streaming TTS or transcript UI]
```

More end-to-end patterns: [feature-pipelines.md#punctuation-streaming-patterns](feature-pipelines.md#punctuation-streaming-patterns).

## JS Events

No pipeline-level JS event callbacks. The native worker processes committed segments automatically; observe `textOut` via live text buffer events (**notify + pull**). Canonical detail: [textbuffer-streaming — Committed text segments](textbuffer-streaming.md#committed-text-segments-onsegment-no-polling).

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onSegment` | `LiveTextBufferSegmentEvent` (notify scalars) | punctuated text committed to `textOut` | set on `createEmptyLiveTextBuffer`; **no text/`meta` on the event** — pull with `readLiveTextSegment` |

```ts
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
} from 'react-native-sherpa-onnx/textbuffer';

const textOut = await createEmptyLiveTextBuffer({
  maxSegments: 2048,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`punct #${e.segmentIndex}`, `total=${e.totalSegments}`);

    // only when you need richness (punctuated body / meta):
    const seg = await readLiveTextSegment(e);
    console.log(seg?.text);
  },
});
```

### `assertStreamingPunctuationCustomConfig(customConfig)`

```ts
function assertStreamingPunctuationCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertStreamingPunctuationCustomConfig } from 'react-native-sherpa-onnx/punctuation';
assertStreamingPunctuationCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `PUNCTUATION_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

## Types

### Core streaming punctuation types (`react-native-sherpa-onnx/punctuation`)

| Type | Description |
| --- | --- |
| `StreamingPunctuationModelType` | `'cnn_bilstm' \| 'auto'` |
| `StreamingPunctuationConcreteModelType` | `'cnn_bilstm'` |
| `STREAMING_PUNCTUATION_MODEL_TYPES` | every `StreamingPunctuationModelType` value |
| `StreamingPunctuationInitializeOptionsShared` | Shared init fields: `numThreads?`, `provider?`, `debug?` |
| `StreamingPunctuationAutoInitializeOptions` | Auto init: `modelSource`, `quantization?`, `modelType?` + shared |
| `StreamingPunctuationCustomInitializeOptions` | Custom init: `initMode: 'custom'`, `modelType: 'cnn_bilstm'`, `customConfig` + shared |
| `StreamingPunctuationInitializeOptions` | Union of auto and custom init options |
| `StreamingPunctuationOptions` | `textInputNormalization?`, `segmentation?` (mode + policy) |
| `PunctuationPipelineHandle` | `stop`, `flush`, `reset`, `getStatus`, `completed`; readonly `instanceId`, `pipelineId` |
| `StreamingPunctuationEngine` | `punctuate`, `destroy`; readonly `instanceId` |
| `PunctuationDetectModelResult` | Return of `detectPunctuationModel()` — shared detection base |
| `StreamingPunctuationCustomConfig` | Custom init path map: `{ cnn_bilstm, bpe_vocab }` |
| `TextInputNormalization` | `'lower' \| 'none'` — input casing normalization before inference (streaming default `'lower'`) |

### Related pipeline types

| Type | Description |
| --- | --- |
| `StreamingPipelineStatus` | `{ pipelineId, isRunning, chunksProcessed, unitsRead, unitsWritten, error, errorCode?, errorProvider?, errorBuffer? }` |
| `StreamingPipelineCompletion` | Settles when the worker fully stops |

Offline types (`PunctuationEngine`, `PunctuationInitializeOptions`, `PunctuateResult`): [punctuation-offline.md](punctuation-offline.md#types).

### Additional exported types

- `StreamingPunctuationCustomPathKey` — File field names for explicit streaming punctuation initialization.

---

## Error codes

| Code | Typical reason |
| --- | --- |
| `PUNCTUATION_INVALID_ARGUMENT` | A blank `instanceId`, a non-live buffer, an init option that is not usable (wrong type, not whole, not finite, a `modelType` other than `cnn_bilstm`, unknown `initMode`, required custom paths missing) |
| `PUNCTUATION_DESTROYED` | A method was called after `destroy()`. |
| `PUNCTUATION_INIT_FAILED` | The online model could not be found, detected (not a streaming CNN-BiLSTM layout) or loaded. `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `PUNCTUATION_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `PUNCTUATION_FAILED` | Runtime inference/pipeline failure in native punctuation processing |
| `PUNCTUATION_OUT_OF_MEMORY` | A punctuation run or the streaming pipeline ran out of memory (a `std::bad_alloc`, or an allocation failure the engine swallowed); the pipeline stops |
| `PUNCTUATION_INSTANCE_NOT_FOUND` | No usable engine for the instance id: never initialized, destroyed natively, or its re-init failed. A method of an engine object after its own `destroy()` throws `PUNCTUATION_DESTROYED` in JS instead (no native call). |
| `PUNCTUATION_INSTANCE_BUSY` | An init of the same instance id already runs, or a running use of its engine (or the release of a destroyed instance's engine) did not end within 10 s, for an init of any kind, a first one too; the engine is unchanged and still usable, try again later. A destroy is never busy. |
| `PUNCTUATION_BUFFER_NOT_FOUND` | Input or output live text buffer id is missing, unknown or released |
| `PUNCTUATION_BUFFER_KIND_MISMATCH` | Buffer kind is not `txt_live_*` where live text is required |
| `PUNCTUATION_BUFFER_NOT_RECORDING` | The input or output live text buffer is not recording |
| `PUNCTUATION_PIPELINE_ALREADY_RUNNING` | A running pipeline of this engine did not stop in time to be replaced (the new start does not run) |
| `PIPELINE_NOT_FOUND` | Pipeline id is unknown (never started). On a pipeline that already completed or was stopped, stop and flush are no-ops and status returns its final state; reset rejects with `PIPELINE_NOT_RUNNING`; flush and reset reject with the error code of a pipeline that failed |
| `PUNCTUATION_PIPELINE_FAILED` | Streaming pipeline runtime failure; `completed` rejects with this `code`. `PIPELINE_FAILED` only when native sends no code. |

Additional `FILEIO_*` errors can occur during model path/source resolution before native init.

---

## Use case examples

<details>
<summary>Punctuate ASR commits as they arrive (no wait for session end)</summary>

Start the punctuation pipeline first, then append ASR segments into `textIn`. Punctuated output shows up on `textOut` while more ASR text is still being appended.

```ts
import { createStreamingPunctuation } from 'react-native-sherpa-onnx/punctuation';
import {
  createEmptyLiveTextBuffer,
  appendLiveTextSegment,
  finalizeLiveTextBuffer,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const engine = await createStreamingPunctuation({
  modelSource: { kind: 'fs', path: '/path/to/punct-cnn-bilstm' },
  modelType: 'auto',
});
const textIn = await createEmptyLiveTextBuffer({ maxSegments: 2048 });
const textOut = await createEmptyLiveTextBuffer({
  maxSegments: 2048,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`punct #${e.segmentIndex}`);
    // only when you need richness:
    const seg = await readLiveTextSegment(e);
    console.log('[punct]', seg?.text);
  },
});

const pipeline = await engine.punctuate(textIn, textOut, { segmentation: { mode: 'off' } });

await appendLiveTextSegment(textIn, 'hello this is an asr output segment');
await appendLiveTextSegment(textIn, 'it has no punctuation markers yet');
// more appends can continue here — do not await completed yet

await finalizeLiveTextBuffer(textIn);
await pipeline.flush();
await pipeline.stop();
await pipeline.completed;

await engine.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineTextBuffer(textIn);
```

</details>

<details>
<summary>Finalize → flush barrier → await `completed`</summary>

After the upstream ASR text buffer is finalized, call `flush` as the required drain barrier before stop/await so trailing punctuation commits land in `textOut`.

```ts
await finalizeLiveTextBuffer(textIn);
await pipeline.flush();
await pipeline.stop();
const done = await pipeline.completed;
console.log('units written', done.unitsWritten);
```

</details>

<details>
<summary>Read punctuated segments after the pipeline settles</summary>

Once `completed` resolves, inspect the output live text buffer for UI freeze-frames or handoff into TTS.

```ts
import { getLiveTextBufferSegments } from 'react-native-sherpa-onnx/textbuffer';

await finalizeLiveTextBuffer(textIn);
await pipeline.flush();
await pipeline.completed;
const segs = await getLiveTextBufferSegments(textOut);
console.log(segs.map((s) => s.text).join(' '));
```

</details>

## Example app


| ![Streaming punctuation: online model, live text input and segmentation off](./images/example/punctuation_streaming_1.png) | ![Streaming punctuation: auto segmentation settings with 3 output segments](./images/example/punctuation_streaming_2.png) | ![Streaming punctuation: punctuated live output with segmentation off](./images/example/punctuation_streaming_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Punctuation (streaming) screen — left: the online punctuation model, the live text input and the segmentation switch set to Off; middle: the auto segmentation settings (synthetic evaluator) after a run; right: the punctuated live output text.*


The monorepo example exposes **Punctuation (streaming)** (`example/src/screens/punctuation-streaming/PunctuationStreamingScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#punctuation-streaming).

---

## See also

- [Punctuation (offline)](punctuation-offline.md)
- [Text buffers — streaming](textbuffer-streaming.md)
- [Text buffers — offline](textbuffer-offline.md)
- [STT streaming](stt-streaming.md)
- [TTS offline](tts-offline.md)
- [Segmentation engine](segmentation-engine.md)
- [Model setup](model-setup.md)
- [Execution providers](execution-providers.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
