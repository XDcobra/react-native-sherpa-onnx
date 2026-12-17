# Streaming Speech-to-Text (STT)

## Introduction

Low-latency online recognition with a **pipeline-first** API. Partial hypotheses stream while you speak; committed segments are appended to the output text buffer.

Import path: **`react-native-sherpa-onnx/stt`**.

For full-file/batch transcription, see [Offline STT](stt-offline.md).

**Naming in this doc:** **`engine`** = `StreamingSttEngine`; **`pipeline`** = `SttPipelineHandle` from `engine.transcribe(...)`.

## Streaming pipeline system

`transcribe` starts a **native worker** that reads **`LiveAudioBuffer`** frames and writes partial + committed **`LiveTextBuffer`** output. Control is exclusively through the returned **`SttPipelineHandle`** (not by pushing audio through JS). For the shared meaning of **`stop` / `flush` / `reset` / `getStatus` / `completed`** and how that ties into buffer finalization, see **[Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)**.

## Quick start

```ts
import {
  createStreamingStt,
  detectSttModel,
} from 'react-native-sherpa-onnx/stt';
import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  getLiveTextBufferPartialSlice,
  getLiveTextBufferSegmentCount,
  getLiveTextBufferSegments,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';

const source: FileSource = { kind: 'fs', path: '/path/to/my-streaming-model' };

const det = await detectSttModel(source);
if (!det.success) throw new Error(det.error ?? 'detectSttModel failed');
if (!det.isStreaming) {
  throw new Error('Detected model is not streaming-capable');
}

const engine = await createStreamingStt({
  modelSource: { kind: 'fs', path: '/path/to/my-streaming-model' },
  modelType: 'auto',
  enableEndpoint: true,
});

const audioIn = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  channelCount: 1,
  ringMs: 120_000,
});

const textOut = await createEmptyLiveTextBuffer({
  windowMaxChars: 65536,
  maxSegments: 2048,
  onSegment: async (e) => {
    const seg = await readLiveTextSegment(e);
    console.log(`[committed ${e.segmentIndex}]`, seg?.text);
  },
});

const pipeline = await engine.transcribe(audioIn, textOut, {
  chunkSize: 3200,
});

await startMicToLiveAudioBuffer(audioIn);

// UI polling example
const tick = setInterval(async () => {
  const partial = await getLiveTextBufferPartialSlice(textOut, 0, 4096);
  const count = await getLiveTextBufferSegmentCount(textOut);
  const segments =
    count > 0
      ? await getLiveTextBufferSegments(textOut, 0, count)
      : [];

  const committed = segments.map((s) => s.text).join(' ');
  const text = [committed, partial].filter(Boolean).join(' ').trim();
  console.log(text);
}, 150);

// stop recording session
await stopMicToLiveAudioBuffer();
clearInterval(tick);

// force final decode + commit pending partial as final segment
await pipeline.flush();

const finalCount = await getLiveTextBufferSegmentCount(textOut);
const finalSegments =
  finalCount > 0
    ? await getLiveTextBufferSegments(textOut, 0, finalCount, {
        includeTokens: true,
        includeTimestamps: true,
      })
    : [];

await pipeline.stop();
await engine.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

With `includeTimestamps: true` each segment has `timestampsUs` (token start times, relative to the segment) and `startTimeUs` (segment start on the stream timeline, µs). Token `i` is at `startTimeUs + timestampsUs[i]`, which places a line on the recording timeline.

All buffer parameters accept refs directly. Raw string ids are optional; malformed ids are rejected early with `AUDIO_INVALID_ARGUMENT` or `TEXT_INVALID_ARGUMENT`.

## Endpoint tuning

Endpoint detection is **on by default on both platforms** (`enableEndpoint: true`); the rule defaults are rule 1 = 2.4 s trailing silence, rule 2 = 1.4 s trailing silence with speech, rule 3 = 20 s utterance cap. The defaults live in one native place, so Android and iOS cannot differ. An omitted or negative rule time is unset and takes the default (a trailing silence or utterance cap of `0` also takes it). The native recognizer applies `enableEndpoint`, `rule1.minTrailingSilenceMs`, `rule2.minTrailingSilenceMs` and `rule3.minUtteranceLengthMs`; the other rule fields are accepted but have no runtime effect. A pipeline `chunkSize` of `0` or less (or unset) uses the default 6400; a value that is not a whole number, or above 30 s of audio at the model rate (480000 samples at 16 kHz), rejects the pipeline start with `STT_INVALID_ARGUMENT`.

Integer init options (`maxActivePaths`, `numThreads`) accept whole numbers only: `1.5` rejects the init with `STT_INVALID_ARGUMENT` (naming the option, "must be a whole number"), it is not rounded. A number option that is not finite (`NaN`, `Infinity`) rejects the init the same way ("must be a finite number"), and so does a negative `dither`. `hotwordsScore` and `blankPenalty` are passed through as given, negative values included. `dither` is accepted but currently has no effect on either platform. Option keys the native side does not know are ignored; an array or object value for a known option rejects the init.

```ts
const engine = await createStreamingStt({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/streaming-zipformer-en' },
  modelType: 'zipformer2_ctc',
  endpointConfig: {
    rule1: {
      mustContainNonSilence: false,
      minTrailingSilenceMs: 1200,
      minUtteranceLengthMs: 0,
    },
    rule2: {
      mustContainNonSilence: true,
      minTrailingSilenceMs: 800,
      minUtteranceLengthMs: 0,
    },
    rule3: {
      mustContainNonSilence: false,
      minTrailingSilenceMs: 0,
      minUtteranceLengthMs: 25000,
    },
  },
});
```

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`LiveAudioBuffer`](audiobuffer-streaming.md) | One live PCM buffer the native worker reads |
| **Text out** | [`LiveTextBuffer`](textbuffer-streaming.md) | Partial hypotheses and committed text segments |
| **Engine** | `StreamingSttEngine` via `createStreamingStt` | `transcribe(audioIn, textOut)` returns `SttPipelineHandle` |
| **Pipeline handle** | `SttPipelineHandle` | `stop` / `flush` / `reset` / `getStatus` / `completed` |

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `transducer`, `nemo_transducer` | `encoder*.onnx`, `decoder*.onnx`, `joiner*.onnx`, `tokens.txt` (optional `bpe.vocab`) | `encoder`, `decoder`, `joiner`, `tokens`, optional `bpeVocab` |
| `paraformer` | `encoder*.onnx`, `decoder*.onnx`, `tokens.txt` | `encoder`, `decoder`, `tokens` |
| `zipformer2_ctc`, `nemo_ctc`, `tone_ctc` | `model*.onnx`, `tokens.txt` | `model`, `tokens` |
| QNN streaming pack of `transducer`, `nemo_transducer` | `encoder.bin`, `decoder.bin`, `joiner.bin`, `tokens.txt` (its `info.txt` states a chunk size) | `qnnEncoder`, `qnnDecoder`, `qnnJoiner`, `tokens` |

A streaming QNN pack runs only with `provider: ['qnn']` on a Snapdragon of the pack's SoC ([Running a QNN pack](execution-providers.md#running-a-qnn-pack)); `modelType: 'auto'` finds its context binaries in the folder, and the `qnn*` keys of a custom init give the same configuration. Mixing them with the ONNX keys, or a context binary path that is not a regular file (a folder), rejects with `STT_INVALID_ARGUMENT`; a path that does not exist rejects with `FILEIO_NOT_FOUND`, as for every `customConfig` file.

Validate category: **`stt_streaming`**. Overview: [README — Speech-to-Text](../README.md#supported-model-types) · detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Stt`).

```ts
import { createStreamingStt } from 'react-native-sherpa-onnx/stt';

const engine = await createStreamingStt({
  initMode: 'custom',
  modelType: 'transducer',
  customConfig: {
    encoder: { kind: 'fs', path: '/path/encoder.onnx' },
    decoder: { kind: 'fs', path: '/path/decoder.onnx' },
    joiner: { kind: 'fs', path: '/path/joiner.onnx' },
    tokens: { kind: 'fs', path: '/path/tokens.txt' },
  },
  enableEndpoint: true,
});
```

## API reference

All signatures below are exported from `react-native-sherpa-onnx/stt`. Use **`detectSttModel`** from the same package for model detection before creating a streaming engine (see [Offline STT — `detectSttModel`](stt-offline.md#detectsttmodelsource-options)). For category-unknown library scans, see [model-detect.md](model-detect.md).

### `detectSttModel(source, options?)`

Shared with offline STT. Check `det.isStreaming === true` for streaming-capable packs before using `createStreamingStt`.

```ts
function detectSttModel(
  source: FileSource,
  options?: { quantization?: QuantizationPreference; modelType?: SttModelType; assetName?: string; debug?: boolean }
): Promise<SttDetectModelResult>;
```

```ts
const det = await detectSttModel({ kind: 'fs', path: '/absolute/path/to/streaming-zipformer-en' });
if (!det.isStreaming) throw new Error('Detected model is not streaming-capable');
```

### `createStreamingStt(options)`

Creates a `StreamingSttEngine` backed by the sherpa-onnx `OnlineRecognizer`. Each engine gets a unique `instanceId`.

```ts
function createStreamingStt(options: StreamingSttInitializeOptions): Promise<StreamingSttEngine>;
```

```ts
const engine = await createStreamingStt({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/streaming-zipformer-en' },
  modelType: 'zipformer2_ctc',
});
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `enableEndpoint` | default true |
| `decodingMethod` | default `'greedy_search'` (blank = default) |
| `maxActivePaths` | whole number, default 4 (below 1 = default) |
| `hotwordsScore` | any number, negative values included, default 1.5 |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |
| `dither` | number ≥ 0, default 0.0 (accepted, no runtime effect) |
| `blankPenalty` | any number, negative values included, default 0.0 |

`hotwordsFile`, `ruleFsts` and `ruleFars` are `FileSource` values (`ruleFsts` / `ruleFars` also a list of them), like offline STT; a raw path string is not accepted.

An option value that is not usable rejects with `STT_INVALID_ARGUMENT` naming the option, before any model file is read and before a running engine of the same instance is touched (see [Endpoint tuning](#endpoint-tuning) for the number rules). With `initMode: 'auto'`, `quantization` is honoured on both platforms. The text options (`decodingMethod`, `provider`, `hotwordsFile`, `ruleFsts`, `ruleFars`, `modelingUnit`, `bpeVocab`) are trimmed of surrounding whitespace on both platforms; a blank value is an unset one (the default applies). A `modelingUnit` that is unknown, or a BPE unit without a `bpeVocab` (the option or the `bpe.vocab` of the model), is an invalid option as well.

**Re-creating an instance.** Creating an engine again under an instance id that exists follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: every later use (a pipeline start) of an id without a usable engine rejects with `STT_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `STT_INSTANCE_BUSY`.

**Re-init and destroy while a run is going on.** A stream call (`feed`, `flush`, `reset`) has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A re-init waits for it, a destroy does not ([engine lifecycle](engine-lifecycle.md#destroy)).

### `engine.transcribe(audioIn, textOut, options?)`

Starts one native STT pipeline for this engine instance.

```ts
transcribe(
  audioIn: LiveAudioBufferIdSource,
  textOut: LiveTextBufferIdSource,
  options?: SttPipelineOptions
): Promise<SttPipelineHandle>;
```

```ts
const pipeline = await engine.transcribe(audioIn, textOut, { chunkSize: 3200 });
```

### `engine.destroy()`

Stops any active pipeline, drops the instance at once (a later use of the id rejects with `STT_INSTANCE_NOT_FOUND`) and resolves without waiting; the native online engine is released when its last running use ends.

```ts
destroy(): Promise<void>;
```

```ts
await engine.destroy();
```

### `pipeline.stop()`

**Hard teardown** of the STT worker: cancels in-flight work and removes the pipeline from the native registry. Call before releasing **`audioIn`** / **`textOut`** if the pipeline might still be running.

```ts
stop(): Promise<void>;
```

### `pipeline.flush()`

**Drain barrier:** forces decode of audio still buffered in the recognizer, runs the **tail** through the segmentation path where applicable, and commits **final** partial text to **`textOut`**. Typical order: stop feeding audio → optional **`finalizeLiveAudioBuffer(audioIn)`** → **`await pipeline.flush()`** → then **`stop()`** / **`await pipeline.completed`**.

```ts
flush(): Promise<void>;
```

**End of audio vs. `flush()`:** when the live input buffer is **finalized** (and its remaining audio drained), the worker ends the recognizer stream. It first appends **silence (zero samples)** to the stream, then signals end of input, then decodes what is left. The recognizer decodes only whole encoder chunks, and signalling end of input alone does not fill the last one: without the padding, an input shorter than one chunk would give an **empty** transcript and a longer one would lose its last words. The padding is `max(0.8 s, (T + 2) × 10 ms)`, where `T` is the chunk size (in feature frames) the model declares in its encoder metadata (`T` for Icefall transducers and zipformer2 CTC, `window_size` for NeMo transducers and NeMo CTC; for example about 1.43 s for a model with `T = 141`); models that declare none (paraformer, T-One CTC) get 0.8 s. The padding is not counted in the audio read, and it adds no audio to your buffers. Token timestamps the recognizer places inside the padding are clamped (not dropped) to the end of the real input. A mid-stream `flush()` does **not** pad, because more audio may still arrive.

### `pipeline.reset()`

Clears **online recognizer stream state** and the current **partial** text view; the pipeline **keeps running**. Use for "new session / same buffers" only when you understand the UX implications.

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

Resolves when the native worker has **fully stopped** (normal completion, `stop()`, output finalized, or error). `reason: 'outputFinalized'` means the output text buffer was finalized while the pipeline ran. A second `transcribe` on the same engine rejects with `STT_PIPELINE_ALREADY_RUNNING`. Prefer awaiting it **after** `flush()` / `stop()` so you do not race teardown.

```ts
readonly completed: Promise<StreamingPipelineCompletion>;
```

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Microphone capture | `LiveAudioBuffer` (`live_*`) | Use `startMicToLiveAudioBuffer(...)` for real-time input. |
| File ingest to live path | `LiveAudioBuffer` (`live_*`) | Stream long files incrementally to avoid large one-shot decode peaks. |
| Streaming enhancement | `LiveAudioBuffer` (`live_*`) | Optional denoise stage before online STT. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Live transcript UI | `LiveTextBuffer` (`txt_live_*`) | Read partial and committed segments while pipeline runs. |
| Streaming punctuation | `LiveTextBuffer` (`txt_live_*`) | Add punctuation before downstream use. |
| Streaming TTS input | `LiveTextBuffer` (`txt_live_*`) | Feed committed text into `createTts().synthesize(LiveText, LiveAudio, { segmentation })`. |

```mermaid
flowchart LR
  A[LiveAudioBuffer] --> B[createStreamingStt().transcribe]
  B --> C[LiveTextBuffer]
  C --> D[UI or streaming punctuation or streaming TTS]
```

More end-to-end patterns: [feature-pipelines.md#stt-streaming-patterns](feature-pipelines.md#stt-streaming-patterns).


## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onPartial` | `LiveTextBufferPartialEvent` (notify scalars) | hypothesis / endpoint update on `textOut` | set on `createEmptyLiveTextBuffer`; **no text on the event** — pull with `readLiveTextPartial` |
| `onSegment` | `LiveTextBufferSegmentEvent` (notify scalars) | text segment committed to `textOut` | Prefer over polling; **no text/`meta` on the event** — pull with `readLiveTextSegment` |

Committed transcripts are **text segments** on the output `LiveTextBuffer`. Live text events are **notify + pull**. Canonical detail: [textbuffer-streaming — Committed text segments](textbuffer-streaming.md#committed-text-segments-onsegment-no-polling).

Live **audio** segment commits (`onSegment` on `createEmptyLiveAudioBuffer`) are a separate concern — they carry **speech** metadata, not STT text. See **[Pipeline audio buffers — live / `onSegment`](audiobuffer-streaming.md#live-buffer-callbacks-onframesappended-vs-onsegment)**.

```ts
import {
  createEmptyLiveTextBuffer,
  readLiveTextPartial,
  readLiveTextSegment,
} from 'react-native-sherpa-onnx/textbuffer';

const textOut = await createEmptyLiveTextBuffer({
  streamEvents: { partial: { enabled: true, minIntervalMs: 0 } },
  onPartial: async (e) => {
    // cheap: enough to know a hypothesis changed (an endpoint commits a segment: onSegment)
    // only when you need the hypothesis text:
    console.log('[partial]', await readLiveTextPartial(e));
  },
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`committed #${e.segmentIndex}`, `total=${e.totalSegments}`);

    // only when you need richness (transcript body / meta):
    const seg = await readLiveTextSegment(e);
    console.log(seg?.text);
  },
});
```

### `assertStreamingSttCustomConfig(customConfig)`

```ts
function assertStreamingSttCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertStreamingSttCustomConfig } from 'react-native-sherpa-onnx/stt';
assertStreamingSttCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `STT_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

## Types

### Streaming-specific STT types (`react-native-sherpa-onnx/stt`)

| Type | Description |
| --- | --- |
| `StreamingSttModelType` | `StreamingSttConcreteModelType \| 'auto'` |
| `StreamingSttConcreteModelType` | `'transducer' \| 'nemo_transducer' \| 'paraformer' \| 'zipformer2_ctc' \| 'nemo_ctc' \| 'tone_ctc'` |
| `STREAMING_STT_MODEL_TYPES` | Readonly runtime list of every `StreamingSttModelType` (`'auto'` last) |
| `StreamingSttInitializeOptions` | Auto or custom init union for `createStreamingStt` |
| `StreamingSttInitializeOptionsBase` | Shared fields: `enableEndpoint?`, `endpointConfig?`, `decodingMethod?`, `maxActivePaths?`, `hotwordsFile?`, `hotwordsScore?`, `modelingUnit?`, `bpeVocab?`, `numThreads?`, `provider?`, `debug?`, … ([hotwords.md](hotwords.md)) |
| `EndpointConfig` | `{ rule1?, rule2?, rule3? }` — three endpoint rules |
| `EndpointRule` | `{ mustContainNonSilence, minTrailingSilenceMs, minUtteranceLengthMs }` |
| `SttPipelineOptions` | `{ chunkSize? }` — samples drained per worker loop |
| `SttPipelineHandle` | Extends `StreamingPipelineHandle` — adds `instanceId` |
| `StreamingSttEngine` | `transcribe(audioIn, textOut, options?)`, `destroy` |
| `StreamingPipelineCompletion` | `{ reason: 'completed' \| 'outputFinalized' \| 'stopped' }` from `completed`. `outputFinalized` means an output buffer was finalized while the pipeline ran. |
| `StreamingPipelineStatus` | Snapshot from `getStatus()` |

Offline engine, detect, model-options, and result types: [stt-offline.md](stt-offline.md#types).

### Additional exported types

- `StreamingSttAutoInitializeOptions`, `StreamingSttCustomInitializeOptions` — Auto-detect and explicit-file variants of `createStreamingStt` options.
- `StreamingSttCustomConfig`, `StreamingSttCustomConfigByModelType`, `StreamingSttCustomPathKey` — Streaming model file layout, its per-family mapping, and the available file field names.
- `StreamingTransducerCustomConfig`, `StreamingQnnTransducerCustomConfig`, `StreamingParaformerCustomConfig`, `StreamingSingleModelCustomConfig` — Streaming ONNX transducer, QNN transducer, Paraformer, and single-model path layouts, respectively.

## Error codes

| Code | Typical reason |
| --- | --- |
| `STT_INIT_FAILED` | Native online recognizer init failed (missing model dir or type, the model did not load; re-creating an existing id is allowed). `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `STT_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `STT_OUT_OF_MEMORY` | Not enough memory to load the model at `createStreamingStt`, or while a pipeline runs. At create it ends the attempt list. |
| `STT_INVALID_ARGUMENT` | An init option that is not usable (see `createStreamingStt`), among them a `modelingUnit` that is unknown or needs a `bpeVocab` that is missing (message prefix `STT_MODELING_UNIT_INVALID` / `STT_BPE_VOCAB_REQUIRED`); custom model paths or `customConfig` values are incomplete or not file sources; a pipeline `chunkSize` that is not whole or too large; an empty or missing `instanceId` on create and on a pipeline start (both platforms; an unknown id is `STT_INSTANCE_NOT_FOUND`) |
| `STT_INSTANCE_NOT_FOUND` | No usable engine for the instance id: never initialized, destroyed natively, or its re-init failed (the id stays registered without an engine); a `transcribe` (pipeline start) on it rejects with this code on both platforms. A method of an engine object after its own `destroy()` throws `STT_DESTROYED` in JS instead (no native call). |
| `STT_INSTANCE_BUSY` | A create of the same instance id already runs, or a running use of its engine did not end within the wait of a re-create: nothing was released or loaded, the engine is still usable. A destroy is never busy |
| `STT_BUFFER_NOT_FOUND` | Input live audio or output live text buffer id is missing, unknown or released |
| `STT_BUFFER_KIND_MISMATCH` | A buffer is not the required live kind |
| `STT_BUFFER_NOT_RECORDING` | The input live audio buffer or the output live text buffer is not recording |
| `STT_SAMPLE_RATE_MISMATCH` | The audio sample rate does not match the model |
| `STT_PIPELINE_ALREADY_RUNNING` | A pipeline already runs on this engine; a second start is rejected |
| `AUDIO_BUFFER_INVALIDATED` | Both platforms: the input live audio buffer was moved into an offline buffer before the pipeline could start; `startPipeline` rejects and nothing runs. `completed` rejects with it too when the input is released while it still records (the pipeline ends instead of waiting). |
| `PIPELINE_FAILED` | The native stream or worker could not be started; for a running pipeline `completed` rejects with the module code of the failure (`STT_OUT_OF_MEMORY`, `STT_TRANSCRIBE_FAILED`, `STT_INTERNAL_ERROR`) and with this `code` only when native sends none |
| `PIPELINE_NOT_FOUND` | Unknown pipeline handle id (flush, reset and status on both platforms; iOS also stop). A pipeline that already completed or was stopped answers stop and flush as a no-op and status with its final state; reset rejects with `PIPELINE_NOT_RUNNING`; flush and reset reject with the error code of a pipeline that failed |
| `PIPELINE_STOP_FAILED`, `PIPELINE_FLUSH_FAILED`, `PIPELINE_RESET_FAILED`, `PIPELINE_STATUS_FAILED` | Stop, flush, reset or status of the pipeline failed natively (stop and status: Android) |
| `STT_DESTROYED` | A method was called after `destroy()`. |
| `STT_DESTROY_FAILED` | The native release failed for the offline or streaming engine. On both platforms, a destroy that runs out of memory rejects with `STT_OUT_OF_MEMORY`. |
| `STT_INTERNAL_ERROR` | The pipeline worker ended on an unexpected native error that no other code names; `completed` rejects with it |

## Use case examples

<details>
<summary>Mic transcription with live partials while the pipeline runs</summary>

Start STT first, then feed the mic — partial/final text arrives on `onSegment` long before you await `pipeline.completed`.

```ts
import { createStreamingStt } from 'react-native-sherpa-onnx/stt';
import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const engine = await createStreamingStt({
  modelSource: { kind: 'fs', path: '/path/to/streaming-stt' },
  modelType: 'auto',
  enableEndpoint: true,
});
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const textOut = await createEmptyLiveTextBuffer({
  maxSegments: 2048,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`committed #${e.segmentIndex}`);
    // only when you need richness:
    const seg = await readLiveTextSegment(e);
    console.log('[final]', seg?.text);
  },
});

const pipeline = await engine.transcribe(audioIn, textOut, { chunkSize: 3200 });
const mic = await startMicToLiveAudioBuffer(audioIn);

// UI already shows partials here — do not await completed yet
await new Promise((r) => setTimeout(r, 15_000));

await mic.stop();
await finalizeLiveAudioBuffer(audioIn);
await pipeline.flush();
await pipeline.completed;

await engine.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>File ingest in parallel with `pipeline.completed`</summary>

Kick off ingest and let STT drain the live ring concurrently; await completion only after the file has been fully pushed and finalized.

```ts
import { createStreamingStt } from 'react-native-sherpa-onnx/stt';
import {
  createEmptyLiveAudioBuffer,
  ingestFileToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const engine = await createStreamingStt({
  modelSource: { kind: 'fs', path: '/path/to/streaming-stt' },
  modelType: 'auto',
});
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const textOut = await createEmptyLiveTextBuffer({
  maxSegments: 4096,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`committed #${e.segmentIndex}`);
    // only when you need richness:
    const seg = await readLiveTextSegment(e);
    console.log(seg?.text);
  },
});

const pipeline = await engine.transcribe(audioIn, textOut);
const ingest = await ingestFileToLiveAudioBuffer(audioIn, { kind: 'fs', path: '/path/to/clip.wav' });

await ingest.done; // file bytes are in the ring; STT may still be decoding
await finalizeLiveAudioBuffer(audioIn);
await pipeline.flush();
await pipeline.completed;

await engine.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>Chain STT live text into streaming punctuation without waiting for STT to finish</summary>

Point punctuation at the same `LiveTextBuffer` STT writes. Punctuated segments appear as soon as STT commits — you await both pipelines only at stop.

```ts
import { createStreamingStt } from 'react-native-sherpa-onnx/stt';
import { createStreamingPunctuation } from 'react-native-sherpa-onnx/punctuation';
import { createEmptyLiveAudioBuffer, startMicToLiveAudioBuffer, finalizeLiveAudioBuffer, releasePipelineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  finalizeLiveTextBuffer,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const stt = await createStreamingStt({ modelSource: { kind: 'fs', path: '/path/to/streaming-stt' }, modelType: 'auto' });
const punct = await createStreamingPunctuation({ modelSource: { kind: 'fs', path: '/path/to/punct-cnn-bilstm' }, modelType: 'auto' });

const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const asrText = await createEmptyLiveTextBuffer({ maxSegments: 2048 });
const punctText = await createEmptyLiveTextBuffer({
  maxSegments: 2048,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`punct #${e.segmentIndex}`);
    // only when you need richness:
    const seg = await readLiveTextSegment(e);
    console.log('[punct]', seg?.text);
  },
});

const sttPipe = await stt.transcribe(audioIn, asrText);
const punctPipe = await punct.punctuate(asrText, punctText, { segmentation: { mode: 'off' } });
const mic = await startMicToLiveAudioBuffer(audioIn);

await new Promise((r) => setTimeout(r, 20_000));
await mic.stop();
await finalizeLiveAudioBuffer(audioIn);
await sttPipe.flush();
await finalizeLiveTextBuffer(asrText);
await punctPipe.flush();
await sttPipe.completed;
await punctPipe.completed;

await stt.destroy();
await punct.destroy();
await releasePipelineTextBuffer(punctText);
await releasePipelineTextBuffer(asrText);
await releasePipelineAudioBuffer(audioIn);
```

</details>

## Example app


| ![Streaming STT: engine switch, input source and Start streaming button](./images/example/stt_streaming_1.png) | ![Streaming STT: live overload engine with auto speech segmentation settings](./images/example/stt_streaming_2.png) | ![Streaming STT: file input and committed live transcript](./images/example/stt_streaming_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Speech-to-Text (streaming) screen — left: the Streaming engine with its model, the microphone input source and the Start streaming button; middle: the Live Overload engine with the Whisper Tiny model and the auto speech segmentation settings; right: a selected file with the committed and partial live transcript after the run.*


The monorepo example exposes **Speech-to-Text (streaming)** (`example/src/screens/stt-streaming/STTStreamingScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#speech-to-text-streaming).

---

## See also

- [Offline STT](stt-offline.md)
- [Pipeline audio buffers — live / streaming](audiobuffer-streaming.md) · [offline](audiobuffer-offline.md)
- [Pipeline text buffers — live / streaming](textbuffer-streaming.md)
- [Model Setup](model-setup.md)
- [Execution Providers](execution-providers.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
