# Voice Activity Detection (streaming)

## Introduction

On-device streaming VAD with a **pipeline-first** API. Detects speech boundaries in live or offline audio and emits speech segments to a segment buffer.

Import path: **`react-native-sherpa-onnx/vad`**.

## Streaming pipeline system

`process` starts a **native VAD worker** that consumes **audio** and emits **speech segments** (and optional speech-state callbacks). Control uses **`VadPipelineHandle`** (`stop`, `flush`, `reset`, `getStatus`, `completed`) — same **registry-backed** pattern as STT/enhancement; see **[Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)**. **Important:** with **`autoFlushOnInputEnded: true`** (quick start), **`finalizeLiveAudioBuffer(audioIn)`** already triggers **terminal draining** — do **not** call **`pipeline.flush()`** again afterward (redundant / race-prone). For **parallel pipelines** (VAD + STT on the same `audioIn`), call each feature's **`flush()`** before **`stop()`** when you need a coordinated end-of-session drain.

## Quick start

### 1) Streaming VAD with live segment output

```ts
import { createStreamingVad, detectVadModel } from 'react-native-sherpa-onnx/vad';
import {
  createEmptyLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveSegmentBuffer,
  readLiveSegment,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

// 1) Preflight detection: verify model layout and selected VAD family.
const det = await detectVadModel(
  { kind: 'fs', path: '/absolute/path/to/vad-model-dir' },
  { modelType: 'auto' }
);
if (!det.success) throw new Error(det.error ?? 'detectVadModel failed');

// 2) Allocate pipeline buffers (live audio in, live segments out).
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const segmentOut = await createEmptyLiveSegmentBuffer({
  sourceAudioBufferId: audioIn,
  spooling: { mode: 'on' },
  streamEvents: { segmentAppended: { enabled: true, minIntervalMs: 0 } },
  onSegmentAppended: async (e) => {
    // cheap: enough for UI timing / count
    console.log('[vad]', e.segmentId, `${e.startSample}-${e.endSample}`, `${e.durationUs / 1000} ms`);
    // only when you need richness:
    const meta = await readLiveSegment(e);
    console.log(meta?.payload);
  },
});

// 3) Create VAD engine (auto-detect is resolved natively before init).
const vad = await createStreamingVad({
  modelSource: { kind: 'fs', path: '/absolute/path/to/vad-model-dir' },
  modelType: det.modelType ?? 'auto',
  sampleRate: 16000,
  runtimeOptions:
    (det.modelType ?? 'silero_vad') === 'ten_vad'
      ? { tenVad: { scoreThreshold: 0.5, minSpeechDurationMs: 250, minSilenceDurationMs: 250, windowSize: 256 } }
      : { sileroVad: { scoreThreshold: 0.5, minSpeechDurationMs: 250, minSilenceDurationMs: 250, windowSize: 512 } },
});

const pipeline = await vad.process({
  audioIn,
  segmentOut,
  options: { chunkSize: 512, autoFlushOnInputEnded: true, speechStateEventMinIntervalMs: 0 },
});
pipeline.onSpeechStateChanged = (e) => {
  console.log('[vad speech]', e.isSpeechDetected);
};

// Feed mic/appended audio into `audioIn` from your audio pipeline.
// For a graceful/natural completion, finalize the live input buffer and wait for completion.
// Do not call pipeline.flush() after finalize; finalize already triggers terminal draining.
const finished = await finalizeLiveAudioBuffer(audioIn);
console.log(finished.info.durationUs);
await pipeline.completed;

await vad.destroy();
await releasePipelineSegmentBuffer(segmentOut);
await releasePipelineAudioBuffer(audioIn);
```

`finalizeLiveAudioBuffer` returns **`LiveAudioBufferFinishedRef`** (`bufferId` + authoritative `info`). See [audiobuffer-streaming — info lifecycle](audiobuffer-streaming.md#info-lifecycle-live-buffers).

### 2) Typical VAD + Streaming STT pipeline

```ts
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';
import { createStreamingStt } from 'react-native-sherpa-onnx/stt';
import { createEmptyLiveAudioBuffer, releasePipelineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveSegmentBuffer,
  getLiveSegmentBufferSegmentCount,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';
import {
  createEmptyLiveTextBuffer,
  getLiveTextBufferPartialSlice,
  getLiveTextBufferSegmentCount,
  getLiveTextBufferSegments,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

// Shared live audio stream: both VAD and STT consume the same source.
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const segmentOut = await createEmptyLiveSegmentBuffer({ sourceAudioBufferId: audioIn, spooling: { mode: 'on' } });
const textOut = await createEmptyLiveTextBuffer({
  windowMaxChars: 65536,
  maxSegments: 2048,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`stt #${e.segmentIndex}`);
    // only when you need richness:
    const seg = await readLiveTextSegment(e);
    console.log('[stt]', seg?.text);
  },
});

const vad = await createStreamingVad({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/vad' },
  modelType: 'auto',
  sampleRate: 16000,
});
const stt = await createStreamingStt({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/streaming-stt' },
  modelType: 'auto',
});

const vadPipeline = await vad.process({ audioIn, segmentOut, options: { chunkSize: 512 } });
const sttPipeline = await stt.transcribe(audioIn, textOut, { chunkSize: 3200 });

// In practice: append mic frames to `audioIn`.
// UI loop: combine STT partial text and current VAD segment count.
const uiTick = setInterval(async () => {
  const partial = await getLiveTextBufferPartialSlice(textOut, 0, 4096);
  const segCount = await getLiveSegmentBufferSegmentCount(segmentOut);
  const committedCount = await getLiveTextBufferSegmentCount(textOut);
  const committed =
    committedCount > 0
      ? (await getLiveTextBufferSegments(textOut, 0, committedCount))
          .map((s) => s.text)
          .join(' ')
      : '';
  console.log(`[segments=${segCount}]`, [committed, partial].filter(Boolean).join(' ').trim());
}, 200);

// Session teardown sequence.
await vadPipeline.flush();
await sttPipeline.flush();
await vadPipeline.stop();
await sttPipeline.stop();
await Promise.all([vadPipeline.completed, sttPipeline.getStatus()]);
clearInterval(uiTick);

await vad.destroy();
await stt.destroy();
await releasePipelineSegmentBuffer(segmentOut);
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`LiveAudioBuffer`](audiobuffer-streaming.md) or [`OfflineAudioBuffer`](audiobuffer-offline.md) | Live PCM or offline file |
| **Segments out** | [`LiveSegmentBuffer`](segmentbuffer-streaming.md) or [`OfflineSegmentBuffer`](segmentbuffer-offline.md) | Match live vs offline audio; live: subscribe via `onSegmentAppended` |
| **Return** | `VadPipelineHandle` / `VadOfflineResult` | Live pipeline handle vs offline batch result |
| **Engine** | `VadEngine` via `createStreamingVad` | `process(...)`, `isSpeechDetected()`, `destroy()` |
| **Pipeline handle (live)** | `VadPipelineHandle` | `onSpeechStateChanged`, `stop` / `flush` / `reset` / `getStatus` / `completed` |

## Segmentation (Optional)

Offline VAD can optionally split the input audio before running detection on each slice. The live `process` path does **not** use `options.segmentation` — use `onSegmentAppended` on the live segment buffer instead.

**Modes (offline):** `'off'` (default — single `runVadOffline` over the whole buffer) | `'auto'` (policy-driven slices; `policy` required). `'manual'` is not supported.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `speech_energy_silence` | ✅ **Default** | Silence/low-energy boundaries; natural speech split points |
| `continuous_frames` | ✅ | Fixed-interval checkpoints; `checkpointIntervalMs` |
| Text evaluators | ❌ | Audio-domain input only |

| | Offline batch | Live pipeline |
| --- | --- | --- |
| **Segmentation** | `options.segmentation` + `onProgress` | Not used — native VAD consumes live stream directly |
| **Progress** | `OrchestrationProgress` per slice (`auto` only) | `onSegmentAppended` on `LiveSegmentBuffer` |
| **Segments as they come** | `onSegment` per written speech segment (`auto` only) | `onSegmentAppended` on `LiveSegmentBuffer` |
| **Cancel** | Runs to completion | `pipeline.stop()` |

```ts
const { summary } = await vad.process({
  audioIn: audio,
  segmentOut: segOut,
  options: {
    segmentation: {
      mode: 'auto',
      policy: { evaluator: 'speech_energy_silence', maxSegmentMs: 120_000 },
    },
    onProgress: (p) => console.log(`slice ${p.currentSegment + 1}/${p.totalSegments}`),
    onSegment: (seg) => console.log(`speech ${seg.startUs}–${seg.endUs} µs`),
  },
});
```

With `mode: 'auto'`, each progress event also carries `currentSegmentStartUs` / `currentSegmentEndUs` (the slice in the input audio), and `onSegment` gets each speech segment (`VadOfflineSegmentEvent`: `segmentIndex`, `startSample`, `endSample`, `sampleRate`, `startUs`, `endUs`, `durationUs`, `confidence?`) right after it is written, before the next slice runs. With `mode: 'off'` the single native pass writes all segments at once and `onSegment` is not called; read `segmentOut` after the call.

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Memory planning: [memory-and-models.md](memory-and-models.md).

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `silero_vad` | `*.onnx` (silero VAD) | `model` |
| `ten_vad` | `*.onnx` (ten VAD) | `model` |

Validate category: **`vad`**. Overview: [README — VAD](../README.md#supported-model-types) · detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Vad`).

```ts
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';

const vad = await createStreamingVad({
  initMode: 'custom',
  modelType: 'silero_vad',
  customConfig: {
    model: { kind: 'fs', path: '/data/models/silero_vad.onnx' },
  },
  sampleRate: 16000,
  runtimeOptions: {
    sileroVad: { scoreThreshold: 0.5, minSpeechDurationMs: 250, minSilenceDurationMs: 250 },
  },
});
```

## API reference

All signatures below are exported from `react-native-sherpa-onnx/vad`.

### `detectVadModel(source, options?)`

File-based detection **without** initializing the engine. Use before `createStreamingVad` to confirm pack layout and model family. Unified cross-feature detection: [model-detect.md](model-detect.md).

```ts
function detectVadModel(
  source: FileSource,
  options?: { modelType?: VadModelType; assetName?: string }
): Promise<VadDetectModelResult>;
```

```ts
const det = await detectVadModel(
  { kind: 'fs', path: '/absolute/path/to/vad-model-dir' },
  { modelType: 'auto' }
);
console.log(det.success, det.modelType, det.paths?.model);
```

### `createStreamingVad(options)`

Creates a `VadEngine`. Init modes: **`auto`** (default — `modelSource` + optional `modelType` / `quantization`) or **`custom`** (`initMode: 'custom'` + `modelType` + `customConfig: { model }`). Shared tuning: `sampleRate`, `runtimeOptions`, `numThreads`, `provider`, `debug`.

```ts
function createStreamingVad(options: VadInitializeOptions): Promise<VadEngine>;
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `sampleRate` | whole number, default 16000 (below 1 = default) |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |
| `scoreThreshold` | number ≥ 0, default 0.5 |
| `minSpeechDurationMs` | whole ms ≥ 0, default 250 |
| `minSilenceDurationMs` | whole ms ≥ 0, default 250 |
| `maxSpeechDurationMs` | whole ms ≥ 0, default 5000 |
| `windowSize` | whole number, default 512 for `silero_vad`, 256 for `ten_vad` (below 1 = default) |

An option value that is not usable rejects with `VAD_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, a negative `scoreThreshold` or duration, or a value of the wrong type. So does an unknown `modelType`, a custom init without `modelType` or `customConfig` (or with required paths missing in it), and an `initMode` other than `'auto'` / `'custom'`. With `initMode: 'auto'`, `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `VAD_INIT_FAILED` (a detected model without a model file too: the model directory is never loaded as a file), `VAD_PROVIDER_FAILED` or `VAD_OUT_OF_MEMORY`.

```ts
const engine = await createStreamingVad({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/vad' },
  modelType: 'silero_vad',
  sampleRate: 16000,
  runtimeOptions: {
    sileroVad: {
      scoreThreshold: 0.5,
      minSpeechDurationMs: 250,
      minSilenceDurationMs: 250,
      maxSpeechDurationMs: 5000,
      windowSize: 512,
    },
  },
});
```

### `engine.process(input)` — live

Starts a native VAD worker on a `LiveAudioBuffer` → `LiveSegmentBuffer` pair. Returns a `VadPipelineHandle` for control and speech-state callbacks.

```ts
process(
  input: VadLiveProcessInput
): Promise<VadPipelineHandle>;
```

```ts
const pipeline = await engine.process({
  audioIn,
  segmentOut,
  options: { chunkSize: 512, autoFlushOnInputEnded: true },
});
pipeline.onSpeechStateChanged = (e) => console.log(e.isSpeechDetected);
```

### `engine.process(input)` — offline batch

Runs a single offline VAD pass (or segmented pass with `mode: 'auto'`). Returns `VadOfflineResult` with `summary` and `segmentBufferId`.

```ts
process(
  input: VadOfflineProcessInput
): Promise<VadOfflineResult>;
```

```ts
const { summary, segmentBufferId } = await engine.process({
  audioIn: offlineAudio,
  segmentOut: offlineSegOut,
});
console.log(summary.segmentCount, segmentBufferId);
```

**Cancel.** Pass an `AbortSignal` as `options.signal` (offline only; a live pipeline stops with `stop()`). It is checked before the call starts and, with `segmentation.mode: 'auto'`, before each segment. A segment that is already running in native code finishes first; with `mode: 'off'` only an abort before the start has an effect. On abort the promise rejects with an error whose `name` is `'AbortError'` and `code` is `'ORCHESTRATION_CANCELLED'` (check with `isOrchestrationCancelledError`) and the SDK releases its slice and staging buffers. An offline `segmentOut` stays empty; a live `segmentOut` keeps the segments appended before the abort. No `onProgress` call follows the rejection. If the signal aborts while the last segment runs, the call still resolves.

```ts
const controller = new AbortController();
const run = engine.process({
  audioIn: offlineAudio,
  segmentOut: offlineSegOut,
  options: { segmentation: { mode: 'auto' }, signal: controller.signal },
});
// elsewhere: controller.abort();
```

### `engine.isSpeechDetected()`

Returns the current VAD speech state without polling the pipeline handle.

```ts
isSpeechDetected(): Promise<boolean>;
```

```ts
const speechNow = await engine.isSpeechDetected();
```

### `engine.destroy()`

Stops the live pipeline of the engine, drops the instance at once (a later use of the id rejects with `VAD_INSTANCE_NOT_FOUND`) and resolves without waiting; a run that is still using the engine finishes on it, and the native VAD instance is released when that last run ends. Concurrent calls share one native call. Other calls after it reject with `VAD_DESTROYED`.

```ts
destroy(): Promise<void>;
```

```ts
await engine.destroy();
```

### `pipeline.onSpeechStateChanged`

Assign after `process` returns to receive VAD speech/activity without polling. Throttle with `speechStateEventMinIntervalMs` in `VadLiveRunOptions`.

```ts
onSpeechStateChanged?: (event: VadSpeechStateChangedEvent) => void;
```

### `pipeline.stop()`

**Hard teardown** of the VAD worker. Resolves after native teardown; the pipeline id is then **terminal**: a second `stop()` and `getStatus()` still resolve (status with its final state), `flush()` resolves (nothing left to flush), while `reset()` rejects with `PIPELINE_NOT_RUNNING`; both reject with the error code of a pipeline that failed. Only an id that never existed rejects with `VAD_PIPELINE_NOT_FOUND`.

```ts
stop(): Promise<void>;
```

### `pipeline.flush()`

**Drain barrier:** forces the worker to **process pending audio** and flush internal state into **`segmentOut`** where applicable. Use when **`autoFlushOnInputEnded`** is **false** or when coordinating **multiple** pipelines on the same audio (flush VAD and STT before stops). **Do not** call after **`finalizeLiveAudioBuffer`** when **`autoFlushOnInputEnded: true`** — finalize already ran terminal draining (see quick start comment).

```ts
flush(): Promise<void>;
```

### `pipeline.reset()`

Clears **VAD runtime state** (e.g. hangover counters) while keeping the pipeline registered; semantics follow native `resetStreamingPipeline` for this worker.

```ts
reset(): Promise<void>;
```

### `pipeline.getStatus()`

Snapshot of worker progress and VAD-specific flags (see `VadPipelineStatus` in Types): the shared pipeline fields `{ pipelineId, isRunning, chunksProcessed, unitsRead, unitsWritten, error, errorCode?, errorProvider?, errorBuffer? }` (see [Streaming pipelines](streaming-pipelines-overview.md)) plus `isFlushing` and `queueDepth`.

```ts
getStatus(): Promise<VadPipelineStatus>;
```

### `pipeline.completed`

Resolves when the worker has **fully stopped** (normal completion after finalize + auto-flush, `stop()`, output finalized, or error). After `stop()`, a replace or `destroy()` it settles from the native `streamingPipelineCompleted` (reason `stopped`), like every pipeline handle, with the worker's own summary (`segmentCount` and `speechDurationUs` included). Only a worker that ended without a summary gives the completion's counts, with `segmentCount` and `speechDurationUs` at `0`. Speech-state callbacks stop at `stop()`. `reason: 'outputFinalized'` means the live segment output was finalized while the pipeline ran. A second live `process` on the same engine while the previous pipeline is still running rejects with `VAD_PIPELINE_ALREADY_RUNNING`. After that pipeline is no longer running, a new start stops any remaining pipeline of the same instance (`completed` resolves with `reason: 'stopped'`) and starts. Use with **`await finalizeLiveAudioBuffer`** in the graceful path shown in the quick start.

## Speech payload (`source: 'vad'`)

Every committed VAD span written to `segmentOut` is `kind: 'speech'` with this payload. Downstream features (SID label, alignment `mode: 'vad'`, …) can filter on `payload.source === 'vad'` without re-running detection.

```ts
{
  source: 'vad';
  engine?: 'vad';
  decision?: 'model';
  score?: number;
}
```

`score` is the mean speech probability over the span when available. See [segmentbuffer-streaming.md](segmentbuffer-streaming.md#segment-payload-contracts).

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Mic or file ingest | `LiveAudioBuffer` (`live_*`) | Primary live source for streaming VAD. |
| Offline file batch source | `OfflineAudioBuffer` (`off_*`) | Used for offline VAD runs through the same engine surface. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Speech event stream | `LiveSegmentBuffer` (`seg_live_*`) | Emits speech boundaries and metadata in real time. |
| Batch segment output | `OfflineSegmentBuffer` (`seg_off_*`) | Output for post-processing/timestamp workflows. |
| Parallel streaming STT | Shared `LiveAudioBuffer` + `LiveTextBuffer` | Common dual-run setup for boundaries + transcript. |

```mermaid
flowchart LR
  A[LiveAudioBuffer] --> B[createStreamingVad().process]
  B --> C[LiveSegmentBuffer]
  A --> D[createStreamingStt().transcribe]
  D --> E[LiveTextBuffer]
```

More end-to-end patterns: [feature-pipelines.md#vad-streaming-patterns](feature-pipelines.md#vad-streaming-patterns).

---


## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onSpeechStateChanged` | `VadSpeechStateChangedEvent` | speech / non-speech transition | assign on `VadPipelineHandle`; throttle with `speechStateEventMinIntervalMs` |
| `onSegmentAppended` | `LiveSegmentBufferSegmentAppendedEvent` (notify scalars) | committed speech span on `segmentOut` | set on `createEmptyLiveSegmentBuffer`; **no `payload` on the event** — pull with `readLiveSegment` |
| `onProgress` | `OrchestrationProgress` | start of each offline segment step | offline segmented only (`mode: 'auto'`); live path: none |
| `onSegment` | `VadOfflineSegmentEvent` | each speech segment written by an offline run | offline segmented only (`mode: 'auto'`); errors thrown by the callback are ignored |

Live segment commits are **notify + pull**. Timing/routing fields come on the event; `payload` (e.g. `source: 'vad'`, score) only after pull. Canonical detail: [segmentbuffer-streaming — Committed segments](segmentbuffer-streaming.md#committed-segments-onsegmentappended-notify--pull).

Shapes: [Types](#types).

```ts
import {
  createEmptyLiveSegmentBuffer,
  readLiveSegment,
} from 'react-native-sherpa-onnx/segmentbuffer';

pipeline.onSpeechStateChanged = (e) => console.log(e.isSpeechDetected);

const segmentOut = await createEmptyLiveSegmentBuffer({
  sourceAudioBufferId: audioIn,
  streamEvents: { segmentAppended: { enabled: true, minIntervalMs: 0 } },
  onSegmentAppended: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`#${e.segmentIndex}`, e.startSample, e.endSample, `${e.durationUs / 1000} ms`);

    // only when you need richness:
    const meta = await readLiveSegment(e);
    console.log('vad payload', meta?.payload);
  },
});
```

### `assertVadCustomConfig(customConfig)`

```ts
function assertVadCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertVadCustomConfig } from 'react-native-sherpa-onnx/vad';
assertVadCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `VAD_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

## Types

### Core VAD types (`react-native-sherpa-onnx/vad`)

| Type | Description |
| --- | --- |
| `VadModelType` | `VadConcreteModelType \| 'auto'` |
| `VadConcreteModelType` | `'silero_vad' \| 'ten_vad'` |
| `VAD_MODEL_TYPES` | Readonly runtime list of every `VadModelType` (`'auto'` last) |
| `VadDetectModelResult` | Return of `detectVadModel()` (`success`, `error?`, `modelType`, `detectedModels`, `paths`, `languages`, `quantization`, `detectionSources`) |
| `VadInitializeOptions` | Discriminated union: `VadAutoInitializeOptions \| VadCustomInitializeOptions` |
| `VadInitializeOptionsShared` | Shared fields: `sampleRate?`, `runtimeOptions?`, `provider?`, `numThreads?`, `debug?` |
| `VadAutoInitializeOptions` | Auto mode: `modelSource`, optional `quantization`, `modelType` |
| `VadCustomInitializeOptions` | Custom mode: `initMode: 'custom'`, `modelType`, `customConfig: VadCustomConfig` |
| `VadRuntimeOptions` | `SileroVadRuntimeOptions \| TenVadRuntimeOptions` — strict model-matched union |
| `VadRuntimeTuningOptions` | `scoreThreshold?`, `minSilenceDurationMs?`, `minSpeechDurationMs?`, `maxSpeechDurationMs?`, `windowSize?` |
| `VadLiveRunOptions` | `chunkSize?`, `autoFlushOnInputEnded?`, `sourceTag?`, `speechStateEventMinIntervalMs?` |
| `VadOfflineRunOptions` | `sourceTag?`, `segmentation?`, `onProgress?`, `onSegment?`, `signal?` |
| `VadOfflineSegmentEvent` | `segmentIndex`, `startSample`, `endSample`, `sampleRate`, `startUs`, `endUs`, `durationUs`, `confidence?` |
| `VadRunOptions` | `VadLiveRunOptions \| VadOfflineRunOptions` |
| `VadLiveProcessInput` | `audioIn` (live), `segmentOut` (live), `options?: VadLiveRunOptions` |
| `VadOfflineProcessInput` | `audioIn` (offline), `segmentOut` (offline or live), `options?: VadOfflineRunOptions` |
| `VadEngine` | `process`, `isSpeechDetected`, `destroy` |
| `VadPipelineHandle` | `instanceId`, `pipelineId`, `completed`, `onSpeechStateChanged?`, `stop`, `flush`, `reset`, `getStatus` |
| `VadPipelineStatus` | `pipelineId`, `isRunning`, `isFlushing`, `queueDepth`, `chunksProcessed`, `unitsRead`, `unitsWritten`, `error` |
| `VadSpeechStateChangedEvent` | `isSpeechDetected`, `pipelineId`, `ts?` |
| `VadSummary` | `chunksProcessed`, `unitsRead`, `unitsWritten`, `segmentCount`, `speechDurationUs` |
| `VadOfflineResult` | `summary: VadSummary`, `segmentBufferId: string` |
| `VadCustomConfig` | `{ model: FileSource }` |
| `VadCustomPathKey` | `'model'` |
| `VadErrorCode` | `{ INVALID_ARGUMENT: 'VAD_INVALID_ARGUMENT' }` |
| `OrchestrationProgress` | Shared offline progress payload (`currentSegment`, `totalSegments`, `fraction`, …) |
| `OrchestrationErrorCode`, `isOrchestrationCancelledError` | Cancel error code (`ORCHESTRATION_CANCELLED`) and a guard for it |
| `DetectionSource` | Trace literals from native detection |
| `DetectedModelEntry` | `{ type: string; modelDir: string }` |

### Related buffer types

| Type | Description |
| --- | --- |
| `LiveAudioBufferIdSource` | Live audio ref or handle passed to `process` (streaming) |
| `OfflineAudioBufferIdSource` | Offline audio ref or handle passed to `process` (batch) |
| `LiveSegmentBufferIdSource` | Live segment buffer for streaming output |
| `OfflineSegmentBufferIdSource` | Offline segment buffer for batch output |

See [audiobuffer-streaming.md](audiobuffer-streaming.md) · [audiobuffer-offline.md](audiobuffer-offline.md) · [segmentbuffer-streaming.md](segmentbuffer-streaming.md).

### Additional exported types

- `ModelDetectResultBase` — Common metadata fields shared by model detection results.
- `OrchestrationCancelledError` — The `AbortError` recognized by `isOrchestrationCancelledError` with code `ORCHESTRATION_CANCELLED`.

---

## Error codes

| Code | Typical reason |
| --- | --- |
| `VAD_BUFFER_NOT_FOUND` | Input/output buffer id is invalid or released |
| `VAD_BUFFER_KIND_MISMATCH` | Buffer kind does not match live/offline VAD path |
| `VAD_BUFFER_EMPTY` | The offline audio input buffer holds no samples |
| `SEGMENT_INVALID_STATE` | An offline run's `seg_off_*` output already holds segments; checked before the run, the same on both platforms |
| `VAD_BUFFER_NOT_RECORDING` | The live audio buffer or the live segment buffer is already finalized when the live pipeline starts; a streaming pipeline needs both recording, so nothing starts |
| `VAD_PIPELINE_ALREADY_RUNNING` | A second live `process` on the same engine while the previous pipeline is still running (checked in JS, before the buffer check), or the live pipeline did not stop in time to be replaced (the new start does not run) |
| `VAD_SAMPLE_RATE_MISMATCH` | The live input sample rate differs from the model rate; nothing starts |
| `VAD_INVALID_ARGUMENT` | A blank `instanceId`, an init option that is not usable (see `createStreamingVad`), a run option that is invalid (for example `onProgress` is not a function), or malformed inputs |
| `VAD_INSTANCE_NOT_FOUND` | No usable engine for this instance id: never initialized, destroyed natively, or its re-init failed (the same on both platforms). A method of an engine object after its own `destroy()` throws `VAD_DESTROYED` in JS instead (no native call). |
| `VAD_INSTANCE_BUSY` | An init of the same instance id is already running, or a running use of its engine (an offline run) did not end within the wait of a re-init; the engine is unchanged and still usable, try again later. A destroy is never busy |
| `VAD_DESTROYED` | A call on an engine after `destroy()` |
| `VAD_INIT_FAILED` | The model could not be found, detected or loaded. `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one); every init rejection carries `attempts`. |
| `VAD_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `AUDIO_BUFFER_INVALIDATED` | The input live audio buffer was moved into an offline buffer before the pipeline could start; the start rejects and nothing runs. `completed` rejects with it too when the input is released while it still records (the pipeline ends instead of waiting). |
| `VAD_PIPELINE_NOT_FOUND` | Pipeline id that never existed (or is no longer remembered) |
| `PIPELINE_NOT_RUNNING` | `reset()` on a pipeline that already completed or was stopped (`flush()` resolves there); a pipeline that failed rejects both with its own error code instead |
| `VAD_INTERNAL_ERROR` | Unexpected native/runtime failure |
| `VAD_OUT_OF_MEMORY` | A native allocation failed (`std::bad_alloc`) while loading the model, during an offline run, or while running a live pipeline; for a running pipeline it stops and `getStatus()` carries it as `errorCode` |
| `ORCHESTRATION_CANCELLED` | Offline `signal` aborted; `name` is `'AbortError'` |
| `VAD_DESTROY_FAILED` | The native release failed unexpectedly. On both platforms, a destroy that runs out of memory rejects with `VAD_OUT_OF_MEMORY`. |
| `VAD_DETECT_FAILED` | `detectVadModel`: native model detection failed. |
| `VAD_FAILED` | Native voice activity detection failed in a way no more specific code covers. |

## Deterministic lifecycle contract

- Graceful finish path (no active ingest): `finalizeLiveAudioBuffer(audioIn)` -> `await pipeline.completed`
- Graceful finish path (active file ingest): `ingest.cancel()` -> `await ingest.done` -> `finalizeLiveAudioBuffer(audioIn)` -> `await pipeline.completed`
- Early abort path: `await pipeline.stop()`
- Do not call `pipeline.flush()` after finalize (redundant and race-prone)
- Treat `VAD_PIPELINE_NOT_FOUND` and `PIPELINE_NOT_RUNNING` as real terminal-state signals, not as success
- Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `VAD_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `VAD_INSTANCE_BUSY`.

- **Re-init and destroy while a run is going on.** An offline detection (`runVadOffline`) or a stream call has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A re-init waits for it, a destroy does not ([engine lifecycle](engine-lifecycle.md#destroy)).
- An offline segment output is populated once, even when VAD finds zero speech segments. A second run using that output rejects with `SEGMENT_INVALID_STATE`.

## Use case examples

<details>
<summary>VAD with custom silence thresholds for noisy environments</summary>

Increase `minSilenceDurationMs` and lower `scoreThreshold` to avoid premature segment cuts in noisy audio.

```ts
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';
import { createEmptyLiveAudioBuffer, finalizeLiveAudioBuffer, releasePipelineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveSegmentBuffer,
  getLiveSegmentBufferSegmentCount,
  readLiveSegment,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const segmentOut = await createEmptyLiveSegmentBuffer({
  sourceAudioBufferId: audioIn,
  spooling: { mode: 'on' },
  onSegmentAppended: async (e) => {
    // cheap: enough for UI timing / count
    console.log('segment', e.segmentId, `${e.durationUs / 1000} ms`);
    // only when you need richness:
    const meta = await readLiveSegment(e);
    console.log(meta?.payload);
  },
});

const vad = await createStreamingVad({
  modelSource: { kind: 'fs', path: '/path/to/silero-vad' },
  modelType: 'silero_vad',
  sampleRate: 16000,
  runtimeOptions: {
    sileroVad: {
      scoreThreshold: 0.4,          // lower = more sensitive
      minSpeechDurationMs: 300,
      minSilenceDurationMs: 600,    // longer silence needed to end segment
      maxSpeechDurationMs: 10000,
      windowSize: 512,
    },
  },
});

const pipeline = await vad.process({
  audioIn,
  segmentOut,
  options: { chunkSize: 512, autoFlushOnInputEnded: true },
});
pipeline.onSpeechStateChanged = (e) => console.log('speech:', e.isSpeechDetected);

// Feed mic audio into audioIn; graceful teardown:
const finished = await finalizeLiveAudioBuffer(audioIn);
await pipeline.completed;

const count = await getLiveSegmentBufferSegmentCount(segmentOut);
console.log(`Detected ${count} speech segments`);
await vad.destroy();
await releasePipelineSegmentBuffer(segmentOut);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>VAD gating for downstream streaming STT (dual-pipeline)</summary>

Feed both VAD and STT pipelines the same `LiveAudioBuffer`. VAD provides segment metadata while STT produces live text from the same audio stream.

```ts
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';
import { createStreamingStt } from 'react-native-sherpa-onnx/stt';
import { createEmptyLiveAudioBuffer, releasePipelineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';
import { createEmptyLiveSegmentBuffer, releasePipelineSegmentBuffer } from 'react-native-sherpa-onnx/segmentbuffer';
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const segmentOut = await createEmptyLiveSegmentBuffer({ sourceAudioBufferId: audioIn, spooling: { mode: 'on' } });
const textOut = await createEmptyLiveTextBuffer({
  maxSegments: 2048,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`stt #${e.segmentIndex}`);
    // only when you need richness:
    const seg = await readLiveTextSegment(e);
    console.log('[stt]', seg?.text);
  },
});

const vad = await createStreamingVad({ modelSource: { kind: 'app', base: 'apkAsset', path: 'models/vad' }, modelType: 'auto', sampleRate: 16000 });
const stt = await createStreamingStt({ modelSource: { kind: 'app', base: 'apkAsset', path: 'models/streaming-stt' }, modelType: 'auto' });

const vadPipeline = await vad.process({ audioIn, segmentOut, options: { chunkSize: 512 } });
const sttPipeline = await stt.transcribe(audioIn, textOut, { chunkSize: 3200 });

// ... feed audio into audioIn ...

await vadPipeline.flush();
await sttPipeline.flush();
await vadPipeline.stop();
await sttPipeline.stop();
await vad.destroy();
await stt.destroy();
await releasePipelineSegmentBuffer(segmentOut);
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>Use VAD segmentation output as anchors for alignment mode `vad`</summary>

Run VAD first to produce speech segments, then pass that segment buffer into alignment `mode: 'vad'`.

```ts
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';
import { createAlignment } from 'react-native-sherpa-onnx/alignment';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createOfflineTextBufferFromText,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import {
  createEmptyOfflineSegmentBuffer,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

const vad = await createStreamingVad({
  modelSource: { kind: 'fs', path: '/path/to/vad-model' },
  modelType: 'auto',
  sampleRate: 16000,
});

const audio = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/audio.wav' });
const vadSegments = await createEmptyOfflineSegmentBuffer({ sourceAudioBufferId: audio });
const transcript = await createOfflineTextBufferFromText('hello world from vad anchored alignment');
const alignedOut = await createEmptyOfflineSegmentBuffer({ sourceAudioBufferId: audio });

try {
  await vad.process({
    audioIn: audio,
    segmentOut: vadSegments,
    options: { chunkSize: 512 },
  });

  const alignment = await createAlignment();
  await alignment.alignTextToAudio(transcript, audio, alignedOut, {
    mode: 'vad',
    granularity: 'word',
    segmentation: { source: 'vad', segmentBuffer: vadSegments },
  });
  await alignment.destroy();
} finally {
  await vad.destroy();
  await releasePipelineTextBuffer(transcript);
  await releasePipelineSegmentBuffer(vadSegments);
  await releasePipelineSegmentBuffer(alignedOut);
  await releasePipelineAudioBuffer(audio);
}
```

</details>

## Example app


| ![VAD: live mode, Silero VAD engine config and file or microphone input](./images/example/vad_1.png) | ![VAD: Start Live, Stop and Abort buttons with runtime status](./images/example/vad_2.png) | ![VAD: event timeline of speech state changes and the first segment result](./images/example/vad_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Voice Activity Detection screen — left: Live mode with the engine config and the input setup; middle: the live controls (Start Live, Stop, Abort) with the runtime status; right: the event timeline with speech state changes and the segment results.*


The monorepo example exposes **Voice Activity Detection** (`example/src/screens/vad/VADScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#voice-activity-detection).

---

## See also

- [Segmentation engine](segmentation-engine.md)
- [Streaming STT](stt-streaming.md)
- [Offline STT](stt-offline.md)
- [Pipeline audio buffers — streaming](audiobuffer-streaming.md) · [offline](audiobuffer-offline.md)
- [Pipeline segment buffers — live / streaming](segmentbuffer-streaming.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
