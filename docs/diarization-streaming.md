# Speaker diarization (streaming)

## Introduction

On-device **true streaming** speaker diarization: continuously identifies "who spoke when" in real-time audio. Powered by **NeMo Sortformer** running natively on **ONNX Runtime (ORT)** with high-performance C++ DSP (Radix-2 FFT + sparse Mel filterbanks) and bounded memory via NeMo smart cache compression.

Import path: **`react-native-sherpa-onnx/diarization`**.

In this guide:
- **`engine`** refers to the `StreamingDiarizationEngine` instance.
- **`pipeline`** refers to the `DiarizationPipelineHandle` returned by `engine.startPipeline(...)`.

For **offline batch diarization** (pyannote + embedding clustering), see [Speaker diarization (offline)](diarization-offline.md).  
For **named speaker timelines** (mapping diarization clusters to enrolled identities via SID), see [Named diarization timeline](diarization-named-timeline.md).

---

## Streaming pipeline system

Calling `engine.startPipeline(audioIn, segmentOut)` registers a **native background worker thread** (`DiarizationStreamingPipelineWorker`):

1. **Drains audio** directly from the native `LiveAudioBuffer` (`PaLiveEntry` on iOS, `LiveEntry` on Android) using cursor handles in chunks (`chunkSize`, default 4096 samples).
2. **Computes Mel spectrograms** using high-performance, zero-allocation C++ DSP (`SortformerFbank`).
3. **Runs Sortformer inference** in ONNX Runtime with persistent FIFO buffers and bounded speaker cache.
4. **Applies post-processing** (channel-wise median filtering + hysteresis thresholding) into time-aligned speaker turns.
5. **Appends segments** directly into the native `LiveSegmentBuffer` (`seg_live_append_segment` on iOS, `outputEntry.appendSegment` on Android) with `kind: 'diarization'` and payload `{"source":"diarization","speaker":S}`.

Shared lifecycle semantics of **`stop` / `flush` / `reset` / `getStatus` / `completed`** are described in **[Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)**.

---

## Quick start

All buffer parameters accept buffer refs directly or raw string IDs.

```ts
import {
  createStreamingDiarization,
  detectDiarizationModel,
} from 'react-native-sherpa-onnx/diarization';
import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveSegmentBuffer,
  getLiveSegmentBufferSegments,
  readLiveSegment,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

// 1. Detect or provide model source
const det = await detectDiarizationModel({
  kind: 'fs',
  path: '/path/to/diar_streaming_sortformer_4spk-v2.1',
});
if (!det.success || !det.isStreaming) {
  throw new Error('Expected streaming diarization model');
}

// 2. Initialize the streaming diarization engine
const engine = await createStreamingDiarization({
  modelSource: {
    kind: 'fs',
    path: '/path/to/diar_streaming_sortformer_4spk-v2.1',
  },
  modelType: 'sortformer',
  onset: 0.5,
  offset: 0.5,
  minDurationOffMs: 500, // Merge turns from the same speaker separated by <= 0.5s
});

console.log('Model properties:', {
  sampleRate: engine.sampleRate,       // 16000
  maxSpeakers: engine.maxSpeakers,     // 4
  feedSamples: engine.feedSamples,     // 160000 (10.0s window)
  strideSamples: engine.strideSamples, // 158720 (9.92s stride)
  latencyUs: engine.latencyUs, // ~10 000 000 (10 s)
});

// 3. Set up pipeline buffers
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: engine.sampleRate });
const segmentOut = await createEmptyLiveSegmentBuffer({
  sourceAudioBufferId: audioIn,
  onSegmentAppended: async (e) => {
    const meta = await readLiveSegment(e);
    const speaker =
      meta?.kind === 'diarization'
        ? (meta.payload as { speaker?: number } | undefined)?.speaker
        : undefined;
    console.log(`Speaker ${speaker ?? '?'}: ${e.startSample} -> ${e.endSample}`);
  },
});

// 4. Start the streaming pipeline
const pipeline = await engine.startPipeline(audioIn, segmentOut, {
  chunkSize: 4096, // Drain step size from audioIn
});

// 5. Ingest live audio (e.g. from mic)
await startMicToLiveAudioBuffer(audioIn);

// ... recording session ...

// 6. Stop recording and flush final tail segments
await stopMicToLiveAudioBuffer();
await pipeline.flush();
await pipeline.stop();
await pipeline.completed;

// 7. Clean up
await releasePipelineSegmentBuffer(segmentOut);
await releasePipelineAudioBuffer(audioIn);
await engine.destroy();
```

---

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`LiveAudioBuffer`](audiobuffer-streaming.md) | Mono PCM at **16 kHz** (`live_*`); mic or file ingest |
| **Segments out** | [`LiveSegmentBuffer`](segmentbuffer-streaming.md) | `seg_live_*`; observe via `onSegmentAppended` / `kind: 'diarization'` |
| **Engine** | `StreamingDiarizationEngine` via `createStreamingDiarization` | Starts pipeline, exposes model properties, manual feed/flush/reset |
| **Pipeline handle** | `DiarizationPipelineHandle` via `engine.startPipeline(...)` | `stop`, `flush`, `reset`, `getStatus`, `completed` |

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `sortformer` | `model.onnx` (or `model.int8.onnx`); optional `metadata.json` | `model`, `metadata?` |

Optional `metadata.json` (or ONNX `metadata_props`) configures streaming constants; defaults apply if neither is present.

Validate category: **`diarization`**. Detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Diarization`).

## API reference

All signatures below are exported from **`react-native-sherpa-onnx/diarization`**.

### `detectDiarizationModel(source, options?)`

Inspects the provided file source. For Sortformer streaming models, returns `isStreaming: true` and populates `paths.model` and optional `paths.metadata`. Unified detection: [model-detect.md](model-detect.md).

```ts
function detectDiarizationModel(
  source: FileSource,
  options?: { modelType?: DiarizationModelType; assetName?: string; debug?: boolean }
): Promise<DiarizationDetectModelResult>;
```

```ts
const det = await detectDiarizationModel({
  kind: 'fs',
  path: '/data/models/diar_streaming_sortformer_4spk-v2.1',
});
console.log(det.isStreaming); // true
console.log(det.modelType);   // 'sortformer'
```

### `createStreamingDiarization(options)`

Creates and initializes the native streaming diarization engine. Init modes: **`auto`** (default — `modelSource` + optional `modelType`) or **`custom`** (`initMode: 'custom'` + `customConfig: { model, metadata? }`). Shared tuning: `onset`, `offset`, `padOnsetUs`, `padOffsetUs`, `minDurationOnMs`, `minDurationOffMs`, `medianWindow`, `chunkLen`, `rightContext`, `fifoLen`, `latencyPreset`, `numThreads`, `provider`, `debug`.

```ts
function createStreamingDiarization(
  options: StreamingDiarizationInitializeOptions
): Promise<StreamingDiarizationEngine>;
```

```ts
// Auto mode
const engine = await createStreamingDiarization({
  modelSource: { kind: 'fs', path: '/path/to/sortformer-folder' },
  modelType: 'sortformer',
  onset: 0.5,
  offset: 0.5,
  minDurationOffMs: 500,
});

// Custom mode
const engine = await createStreamingDiarization({
  initMode: 'custom',
  modelType: 'sortformer',
  customConfig: {
    model: { kind: 'fs', path: '/path/to/sortformer.onnx' },
    metadata: { kind: 'fs', path: '/path/to/metadata.json' },
  },
});
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |
| `onset` | in [0, 1], default 0.5 |
| `offset` | in [0, 1], default 0.5 |
| `padOnsetUs` | whole number of µs >= 0, default 0 |
| `padOffsetUs` | whole number of µs >= 0, default 0 |
| `minDurationOnMs` | in ms, default 0 |
| `minDurationOffMs` | in ms, default 500 |
| `medianWindow` | whole number of model frames, default 11 (below 1 = default) |
| `chunkLen` | whole number of model frames, default -1 (below 1 = from the model metadata) |
| `rightContext` | whole number of model frames, default -1 (below 0 = from the model metadata) |
| `fifoLen` | whole number of model frames, default -1 (below 1 = from the model metadata) |

An option value that is not usable rejects with `DIARIZATION_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`medianWindow: 2.5`; it is never rounded), a number that is not finite, a range option outside its range, or a value of the wrong type. The model is resolved by the TypeScript layer (an auto source is detected there with its `quantization`, honoured on both platforms with a per-file fallback); a missing streaming model path rejects with `DIARIZATION_INIT_FAILED`. A model that cannot be found or loaded rejects with `DIARIZATION_INIT_FAILED`, `DIARIZATION_PROVIDER_FAILED` or `DIARIZATION_OUT_OF_MEMORY`.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `DIARIZATION_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `DIARIZATION_INSTANCE_BUSY`. Offline and streaming engines are separate registries.

**Re-init and destroy while a run is going on.** A stream call (`feed`, `flush`, `reset`) has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A re-init waits for it, a destroy does not ([engine lifecycle](engine-lifecycle.md#destroy)).

Engine read-only properties after init: `instanceId`, `sampleRate` (always `16000`), `maxSpeakers` (e.g. `4`), `feedSamples`, `strideSamples`, `latencyUs`.

### `engine.startPipeline(audioIn, segmentOut, options?)`

Starts a native background worker thread draining `audioIn` and appending speaker turns to `segmentOut`. `audioIn` must be a live audio buffer (`live_*`); `segmentOut` must be a live segment buffer (`seg_live_*`).

```ts
startPipeline(
  audioIn: LiveAudioBufferIdSource,
  segmentOut: LiveSegmentBufferIdSource,
  options?: StreamingDiarizationOptions
): Promise<DiarizationPipelineHandle>;
```

```ts
const pipeline = await engine.startPipeline(audioIn, segmentOut, { chunkSize: 4096 });
```

### `engine.feed(audioIn)`

Manually feeds an offline audio buffer to the engine's accumulation buffer. If enough audio has accumulated (≥ feed window), triggers forward steps and returns newly finalized segments.

```ts
feed(
  audioIn: OfflineAudioBufferIdSource,
  options?: { signal?: AbortSignal }
): Promise<Array<{ start: number; end: number; speaker: number }>>;
```

```ts
const segments = await engine.feed(offlineAudioBuf, { signal });
```

`options.signal` is checked before the native call. A feed that has started runs to the end, because it updates the engine state; in a loop over chunks the next `feed` rejects with `name: 'AbortError'`, `code: 'ORCHESTRATION_CANCELLED'`. `flush(options?)` takes the same option.

### `engine.flush()`

Flushes remaining trailing audio in the accumulation buffer (zero-padding to window size), post-processes final predictions, and returns final segments.

```ts
flush(
  options?: { signal?: AbortSignal }
): Promise<Array<{ start: number; end: number; speaker: number }>>;
```

```ts
const tailSegments = await engine.flush();
```

### `engine.reset()`

Resets internal streaming state: clears the FIFO buffer, speaker cache, silence tracking profile, and audio accumulator.

```ts
reset(): Promise<void>;
```

```ts
await engine.reset();
```

### `engine.destroy()`

Unloads the native ONNX Runtime session, frees C++ DSP scratch buffers, and unregisters the native instance. A destroy never waits and is never busy: the id is gone at once (a native call on it rejects with `DIARIZATION_INSTANCE_NOT_FOUND`; a method of the destroyed engine object throws `DIARIZATION_DESTROYED` in JS), the running pipeline of the engine ends with completion reason `stopped`, and the engine is released when the last running use ends. Destroying an unknown id resolves.

```ts
destroy(): Promise<void>;
```

```ts
await engine.destroy();
```

### `pipeline.stop()`

Signals the worker thread to stop and unregisters the pipeline. Call before releasing the associated audio and segment buffers.

```ts
stop(): Promise<void>;
```

### `pipeline.flush()`

Forces an in-band flush of any buffered audio while the pipeline continues running.

```ts
flush(): Promise<void>;
```

### `pipeline.reset()`

Resets the native engine state in-band without stopping the pipeline worker.

```ts
reset(): Promise<void>;
```

### `pipeline.getStatus()`

Returns current metrics for the pipeline worker.

```ts
getStatus(): Promise<StreamingPipelineStatus>;
```

```ts
const status = await pipeline.getStatus();
console.log(status.isRunning, status.chunksProcessed, status.unitsWritten);
```

### `pipeline.completed`

A Promise that settles when the worker loop exits (normally, via `stop()`, when an output buffer is finalized, or via error). `reason: 'outputFinalized'` means the live segment output was finalized while the pipeline ran. A second `startPipeline` on the same engine stops the running pipeline, whose `completed` resolves with `reason: 'stopped'`, and then starts.

```ts
readonly completed: Promise<StreamingPipelineCompletion>;
```

```ts
await pipeline.completed;
// { pipelineId, reason: 'completed' | 'outputFinalized' | 'stopped' | 'error', chunksProcessed, unitsRead, unitsWritten, error }
```

---

### Streaming latency profiles

NeMo Sortformer supports dynamic sequence lengths. Configure `chunkLen`, `rightContext`, and `fifoLen` to trade off latency vs accuracy — or pass a pack-defined `latencyPreset` when `metadata.json` ships a `latency_presets` map (Nemotron-3).

Sortformer reads geometry from top-level fields in valid `metadata.json`. A requested preset can override geometry from its entry in `latency_presets`.

| Profile | `chunkLen` | `rightContext` | `fifoLen` | Latency | Stride (Update Rate) | Use Case |
| --- | --- | --- | --- | --- | --- | --- |
| **High Latency (pack / SDK default)** | `124` | `1` | `124` | **10.00s** | **9.92s** (~1 update / 10s) | Pre-recorded file ingestion & maximum DER accuracy |
| **Low Latency** *(opt-in for live mic)* | `6` | `7` | `188` | **1.04s** | **0.48s** (~2 updates/sec) | Interactive real-time mic streaming & live meetings |
| **Ultra-Low Latency** | `3` | `1` | `188` | **0.32s** | **0.24s** (~4 updates/sec) | Ultra-fast speaker change detection |

```ts
const engine = await createStreamingDiarization({
  modelSource: { kind: 'fs', path: '/path/to/sortformer-folder' },
  chunkLen: 6,
  rightContext: 7,
  fifoLen: 188,
});
console.log(engine.latencyUs); // 1040000
```

**Nemotron-3** (`diar_streaming_nemotron3_sortformer_8spk*`) uses the same Sortformer streaming API and runner. Pack metadata includes named presets (`offline`, `low_latency`, `very_low_latency`, `ultra_low_latency`). The pack default is **`offline`** (`default_latency_preset` in `metadata.json`, ≈30.4s) — pass `latencyPreset: 'low_latency'` (or lower) for live mic. Prefer presets over hard-coded v2.1 numbers:

```ts
// File / batch: large buffer (≈30.4s) — still createStreamingDiarization + feed()
const offlineEngine = await createStreamingDiarization({
  modelSource: { kind: 'fs', path: '/path/to/diar_streaming_nemotron3_sortformer_8spk-int8' },
  latencyPreset: 'offline',
});

// Live mic
const liveEngine = await createStreamingDiarization({
  modelSource: { kind: 'fs', path: '/path/to/diar_streaming_nemotron3_sortformer_8spk-int8' },
  latencyPreset: 'low_latency',
});
```

Explicit `chunkLen` / `rightContext` / `fifoLen` still override a preset when set. This is **not** the pyannote offline path — see [diarization-offline.md](diarization-offline.md).

---

## Diarization payload (`source: 'diarization'`)

Same contract as offline — each speaker turn appended to `segmentOut` is `kind: 'diarization'` with `{ source: 'diarization', speaker }`. Full shape: [diarization-offline.md#diarization-payload-source-diarization](diarization-offline.md#diarization-payload-source-diarization).

---

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Mic live ingestion | `LiveAudioBuffer` (`live_*`) | Microphone feeds audio directly to input buffer |
| File live ingestion | `ingestFileToLiveAudioBuffer` | Real-time file playback into live buffer |
| Denoised audio | `StreamingEnhancementEngine` | Clean speech output feeds diarization input |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Speaker turn events | `LiveSegmentBuffer.onSegmentAppended` | Real-time speaker activity detection |
| Named timeline mapping | `mapDiarizationToNames` | Combines diarization clusters with SID enrollment gallery |
| UI timeline rendering | `LiveSegmentBuffer` reads | Renders live speaker diarization ribbons in the UI |

```mermaid
flowchart LR
  Mic[Microphone / Ingest] --> LiveAudio[LiveAudioBuffer 16kHz]
  LiveAudio --> NativeWorker[DiarizationStreamingPipelineWorker]
  subgraph NativeEngine [Native C++ Streaming Engine]
    NativeWorker --> Fbank[SortformerFbank DSP]
    Fbank --> ORT[Sortformer ONNX Runtime]
    ORT --> PostProc[Post Processor]
  end
  PostProc --> LiveSeg[LiveSegmentBuffer kind: diarization]
  LiveSeg --> UI[Real-time Speaker Timeline UI]
  LiveSeg --> SID[Speaker Identification]
```

---


## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onSegmentAppended` | `LiveSegmentBufferSegmentAppendedEvent` (notify scalars) | native worker appends a speaker turn to `LiveSegmentBuffer` | set on `createEmptyLiveSegmentBuffer`; **no `payload` on the event** — pull with `readLiveSegment` |

Live segment commits are **notify + pull**. Timing/routing fields come on the event; `payload.speaker` (cluster index) only after pull. Canonical detail: [segmentbuffer-streaming — Committed segments](segmentbuffer-streaming.md#committed-segments-onsegmentappended-notify--pull).

```ts
import {
  createEmptyLiveSegmentBuffer,
  readLiveSegment,
} from 'react-native-sherpa-onnx/segmentbuffer';

const segmentOut = await createEmptyLiveSegmentBuffer({
  sourceAudioBufferId: audioIn,
  streamEvents: { segmentAppended: { enabled: true, minIntervalMs: 0 } },
  onSegmentAppended: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`#${e.segmentIndex}`, e.startSample, e.endSample, `${e.durationUs / 1000} ms`);

    // only when you need richness (speaker cluster):
    const meta = await readLiveSegment(e);
    const speaker =
      meta?.kind === 'diarization'
        ? (meta.payload as { speaker?: number } | undefined)?.speaker
        : undefined;
    console.log(`Speaker ${speaker ?? '?'}`);
  },
});
```

---

## Types

### Streaming diarization types (`react-native-sherpa-onnx/diarization`)

| Type | Description |
| --- | --- |
| `StreamingDiarizationConcreteModelType` | `'sortformer'` |
| `StreamingDiarizationModelType` | `'sortformer' \| 'auto'` |
| `StreamingDiarizationInitializeOptionsShared` | Shared tuning: `onset`, `offset`, `padOnsetUs`, `padOffsetUs`, `minDurationOnMs`, `minDurationOffMs`, `medianWindow`, `chunkLen`, `rightContext`, `fifoLen`, `latencyPreset`, `numThreads`, `provider`, `debug` |
| `StreamingDiarizationAutoInitializeOptions` | Auto init: `modelSource`, `quantization?`, `modelType?` + shared tuning |
| `StreamingDiarizationCustomInitializeOptions` | Custom init: `initMode: 'custom'`, `modelType`, `customConfig: { model, metadata? }` + shared tuning |
| `StreamingDiarizationInitializeOptions` | Union of auto and custom init options |
| `StreamingDiarizationOptions` | Pipeline start options: `{ chunkSize?: number }` |
| `StreamingDiarizationEngine` | `startPipeline`, `feed`, `flush`, `reset`, `destroy` + read-only props (`instanceId`, `sampleRate`, `maxSpeakers`, `feedSamples`, `strideSamples`, `latencyUs`) |
| `DiarizationPipelineHandle` | `stop`, `flush`, `reset`, `getStatus`, `completed` + read-only `instanceId`, `pipelineId` |
| `DiarizationDetectModelResult` | Return of `detectDiarizationModel()` |
| `DiarizationCustomConfig` | `{ model: FileSource; metadata?: FileSource }` |

### Shared pipeline types (`react-native-sherpa-onnx/audiobuffer`)

| Type | Description |
| --- | --- |
| `StreamingPipelineStatus` | `{ pipelineId, isRunning, chunksProcessed, unitsRead, unitsWritten, error, errorCode?, errorProvider?, errorBuffer? }` |
| `StreamingPipelineCompletion` | `{ pipelineId, reason: 'completed' \| 'outputFinalized' \| 'stopped' \| 'error', chunksProcessed, unitsRead, unitsWritten, error }` |

### Related buffer types

| Type | Description |
| --- | --- |
| `LiveAudioBufferIdSource` | Live audio ref passed to `startPipeline` |
| `LiveSegmentBufferIdSource` | Live segment buffer for pipeline output |
| `OfflineAudioBufferIdSource` | Offline audio ref passed to `engine.feed` |

See [audiobuffer-streaming.md](audiobuffer-streaming.md) · [segmentbuffer-streaming.md](segmentbuffer-streaming.md).

### Additional exported types

- `DiarizationCustomPathKey` — File field names for an explicit diarization model configuration.
- `StreamingDiarizationFeedOptions` — Options for submitting samples to the streaming diarization engine.

---

## Error codes

- Import `DiarizationErrorCode` as a type from `react-native-sherpa-onnx/diarization` for the corresponding code strings.

| Error code | Explanation |
| --- | --- |
| `DIARIZATION_DETECT_FAILED` | Model detection failed or input directory is invalid. |
| `DIARIZATION_INIT_FAILED` | Engine initialization failed (missing model file, invalid ONNX structure, or ORT initialization error). `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `DIARIZATION_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `DIARIZATION_INFERENCE_FAILED` | A `feed` / `flush` inference failed in the native engine. |
| `DIARIZATION_OUT_OF_MEMORY` | The streaming pipeline ran out of memory and stopped. |
| `DIARIZATION_FAILED` | General streaming runtime error (e.g. a `feed` / `flush` failure without a module code, pipeline start failure). |
| `DIARIZATION_BUFFER_NOT_FOUND` | Referenced audio or segment buffer ID does not exist or was already released. An empty id is also this code. |
| `DIARIZATION_BUFFER_KIND_MISMATCH` | The audio input is not a `live_*` buffer, or the segment output is not a `seg_live_*` buffer. |
| `DIARIZATION_BUFFER_NOT_RECORDING` | The live audio buffer or the live segment buffer is already finalized when `startPipeline` is called; a streaming pipeline needs both recording, so nothing starts. |
| `DIARIZATION_PIPELINE_ALREADY_RUNNING` | A running pipeline of this engine did not stop in time to be replaced (the new start does not run). |
| `DIARIZATION_SAMPLE_RATE_MISMATCH` | The live input sample rate differs from the model rate; nothing starts. |
| `AUDIO_BUFFER_INVALIDATED` | The input live audio buffer was moved into an offline buffer before the pipeline could start; the start rejects and nothing runs. `completed` rejects with it too when the input is released while it still records (the pipeline ends instead of waiting). |
| `DIARIZATION_INSTANCE_NOT_FOUND` | No usable engine for the `instanceId`: never initialized, destroyed natively, or its re-init failed (also when that happens while a pipeline starts; a running pipeline whose engine is destroyed or re-initialized ends quietly as `stopped`). A method of an engine object after its own `destroy()` throws `DIARIZATION_DESTROYED` in JS instead (no native call). |
| `DIARIZATION_INSTANCE_BUSY` | An init of the same instance id already runs, or a running use of its engine did not end within the wait of a re-init; the engine is unchanged and still usable, try again later. A destroy is never busy. |
| `DIARIZATION_INVALID_ARGUMENT` | A blank `instanceId`, an init option that is not usable (wrong type, not whole, not finite, out of range, model path missing), or malformed parameters (e.g. non-live buffer passed to `startPipeline`). A detected offline model passed to `createStreamingDiarization` also uses this code. |
| `DIARIZATION_DESTROYED` | A method was called after `destroy()`. |
| `DIARIZATION_FAILED` | Fatal pipeline worker exception; `completed` rejects with this `code`. `PIPELINE_FAILED` only when native sends no code. |
| `DIARIZATION_OUT_OF_MEMORY` | A native allocation failed; the pipeline stops and `completed` rejects with this `code`. |

---

## Platform notes

- **Android**:
  - Worker thread runs in `DiarizationStreamingPipelineWorker.kt`.
  - Audio drained from `LiveEntry` cursor $\rightarrow$ JNI $\rightarrow$ `StreamingDiarizationWrapper` $\rightarrow$ `LiveSegmentEntry.appendSegment(...)`.
  - Runs on ONNX Runtime with the CPU, NNAPI or XNNPACK provider.
- **iOS**:
  - Worker thread runs in `DiarizationStreamingPipelineWorker.mm`.
  - Audio drained from `PaLiveEntry` cursor $\rightarrow$ C++ `StreamingDiarizationWrapper` $\rightarrow$ `seg_live_append_segment(...)`.
  - Runs on ONNX Runtime with the CPU or Core ML provider.
  - Direct C++ memory access.
- **DSP & Inference**:
  - 100% portable C++ DSP (`SortformerFbank`): Radix-2 FFT with precomputed twiddle tables, periodic Hann window, and sparse Slaney Mel filterbank.
  - Zero dynamic heap allocation in steady-state streaming loops.
  - NeMo Smart Cache Compression bounds RAM usage to constant size over infinite streaming sessions.

---

## Live overload — intentionally out of scope

Diarization will **not** receive a live-overload API (offline weights on live buffers via the shared segmentation engine), and that is **not** planned for the future.

### Why

- Offline diarization already runs **pyannote sliding windows** internally inside one `diarize` call. The segmentation engine is not needed to keep model inputs window-sized or prevent OOM.
- Live overload commits slices and runs the **offline** feature per commit (as with SID). Per-slice `diarize` yields **local** cluster IDs without stable speaker identity across the session (e.g. cluster 0 in chunk A could be speaker 2 in chunk B), resulting in poor live tracking.
- Solving that would require session-wide re-clustering or maintaining custom cross-chunk state — an entirely different architecture that is fundamentally what true streaming models like Sortformer do.

### What to use instead

| Need | Path |
| --- | --- |
| Batch who-spoke-when | Offline `createDiarization` / `diarize` ([diarization-offline.md](./diarization-offline.md)) |
| Live / low-latency diarization | True streaming Sortformer via `createStreamingDiarization` (this guide) |
| Named speakers on an offline timeline | [Named diarization timeline (SID × Diarization)](./diarization-named-timeline.md) |

*(Contrast: SID **does** provide live overload (`labelLiveSegments`) because each speech utterance is independently matched against a fixed enrollment gallery — a composition that does not apply to anonymous unsupervised clustering).*

## Use case examples

<details>
<summary>Mic diarization with live `onSegmentAppended` updates</summary>

Start the Sortformer pipeline, open the mic, and render speaker turns as they append — do not await `completed` before showing the first turns.

```ts
import { createStreamingDiarization } from 'react-native-sherpa-onnx/diarization';
import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveSegmentBuffer,
  readLiveSegment,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

const engine = await createStreamingDiarization({
  modelSource: { kind: 'fs', path: '/path/to/diar_streaming_sortformer_4spk-v2.1' },
  modelType: 'sortformer',
});
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: engine.sampleRate });
const segmentOut = await createEmptyLiveSegmentBuffer({
  sourceAudioBufferId: audioIn,
  onSegmentAppended: async (e) => {
    const meta = await readLiveSegment(e);
    const speaker =
      meta?.kind === 'diarization'
        ? (meta.payload as { speaker?: number } | undefined)?.speaker
        : undefined;
    console.log(`spk ${speaker ?? '?'}`, e.startSample, e.endSample);
  },
});

const pipeline = await engine.startPipeline(audioIn, segmentOut, { chunkSize: 4096 });
await startMicToLiveAudioBuffer(audioIn);

await new Promise((r) => setTimeout(r, 60_000));

await stopMicToLiveAudioBuffer();
await pipeline.flush();
await pipeline.stop();
await pipeline.completed;

await releasePipelineSegmentBuffer(segmentOut);
await releasePipelineAudioBuffer(audioIn);
await engine.destroy();
```

</details>

<details>
<summary>Keep consuming turns, then finalize/flush and await settle</summary>

UI can keep reading `onSegmentAppended` throughout the session; only at the end flush the tail and await `completed` before releasing buffers.

```ts
await stopMicToLiveAudioBuffer();
await pipeline.flush(); // emit trailing speaker turns
await pipeline.stop();
const done = await pipeline.completed;
console.log('chunks', done.chunksProcessed);
await releasePipelineSegmentBuffer(segmentOut);
await releasePipelineAudioBuffer(audioIn);
await engine.destroy();
```

</details>

<details>
<summary>Mid-run `flush` / `reset` without tearing down the session</summary>

Force a soft barrier or clear model state while the pipeline handle stays alive — useful when the conversation context changes but mic capture continues.

```ts
await pipeline.flush();
const status = await pipeline.getStatus();
console.log(status.isRunning, status.unitsWritten);

await pipeline.reset(); // clear Sortformer state; pipeline keeps running
// continue feeding audioIn; new turns keep appending to segmentOut
```

</details>

## Example app


| ![Streaming diarization: Sortformer model setup with latency profile choices](./images/example/diarization_streaming_1.png) | ![Streaming diarization: active speaker cards and meeting airtime analytics](./images/example/diarization_streaming_2.png) | ![Streaming diarization: speaker turn timeline and pipeline diagnostics](./images/example/diarization_streaming_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Speaker diarization (streaming) screen — left: the model and engine setup with the streaming latency profiles; middle: the active speaker cards and the airtime analytics; right: the speaker turn timeline and the pipeline diagnostics with the event log.*


The monorepo example exposes **Speaker diarization (streaming)** as a developer showcase for this API. See [example/README.md](../example/README.md#speaker-diarization-streaming).

---

## See also

- [Diarization (offline)](diarization-offline.md)
- [Named diarization timeline (SID × Diarization)](diarization-named-timeline.md)
- [Speaker identification (offline)](speaker-identification-offline.md)
- [Pipeline audio buffers — live / streaming](audiobuffer-streaming.md)
- [Pipeline segment buffers — live / streaming](segmentbuffer-streaming.md)
- [Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)
- [Model setup](model-setup.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
