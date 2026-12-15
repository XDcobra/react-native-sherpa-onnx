# Speech enhancement (streaming)

## Introduction

On-device streaming speech denoising with a **pipeline-first** API. A native worker drains a live audio input buffer frame-by-frame and appends denoised PCM to a live output buffer — no per-chunk JS bridging for steady-state audio. For offline batch enhancement, see [Speech enhancement (offline)](enhancement-offline.md).

Import path: **`react-native-sherpa-onnx/enhancement`**.

If the enhancement model rate is not `16000`, set live buffer `sampleRate` explicitly to the model rate from `getSampleRate()`.

## Streaming pipeline system

`enhance` registers a **native worker** that drains **`inputBuf`** in frame-sized steps and appends denoised PCM to **`outputBuf`**. Audio enters via buffer producers (mic, append, upstream pipeline); control the worker through **`EnhancementPipelineHandle`**. Shared semantics of **`stop` / `flush` / `reset` / `getStatus` / `completed`** are described in **[Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)**. **Streaming enhancement** is special in that **finalizing the live input audio buffer** normally causes the worker to **auto-flush and stop**; explicit `flush()` is still available for mid-run tail flush without stopping.

## Quick start

All buffer parameters accept refs directly. Raw string ids are optional; malformed ids are rejected early with `AUDIO_INVALID_ARGUMENT`.

**`inputBuf`** / **`outputBuf`** below are the **input** and **output** live pipeline buffers from the intro; PCM moves natively between them while the worker runs — no per-chunk JS bridging for steady-state audio.

```ts
import { createStreamingEnhancement } from 'react-native-sherpa-onnx/enhancement';
import {
  createEmptyLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

const denoiser = await createStreamingEnhancement({
  modelSource: { kind: 'fs', path: '/absolute/path/to/enhancement-model-dir' },
  modelType: 'auto',
});

const sr = await denoiser.getSampleRate();
const inputBuf = await createEmptyLiveAudioBuffer({ sampleRate: sr });
const outputBuf = await createEmptyLiveAudioBuffer({
  sampleRate: sr,
  onFramesAppended: (e) => {
    if (e.source !== 'enhancement') return;
    console.log(
      'enhanced frames',
      e.frameCount,
      'total',
      e.totalSamplesWritten,
      e.sampleRate
    );
  },
});

const pipeline = await denoiser.enhance(inputBuf, outputBuf);

// Mic or other source feeds inputBuf; the pipeline appends to outputBuf and fires onFramesAppended.

await pipeline.stop();
outputBuf.unsubscribeEvents();
inputBuf.unsubscribeEvents();
await releasePipelineAudioBuffer(inputBuf);
await releasePipelineAudioBuffer(outputBuf);
await denoiser.destroy();
```

The pipeline handle supports **`flush()`** / **`reset()`** / **`getStatus()`** while running. When the input buffer **finalizes**, the worker auto-flushes and stops.

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`LiveAudioBuffer`](audiobuffer-streaming.md) | Ring/spool buffer the denoiser drains (mic, append, or upstream pipeline) |
| **Audio out** | [`LiveAudioBuffer`](audiobuffer-streaming.md) | Separate live buffer; native worker appends denoised PCM |
| **Engine** | `StreamingEnhancementEngine` via `createStreamingEnhancement` | `enhance(audioIn, audioOut)` returns `EnhancementPipelineHandle` |
| **Pipeline handle** | `EnhancementPipelineHandle` | `stop` / `flush` / `reset` / `getStatus` / `completed` |

---

## Segmentation (Optional)

Streaming enhancement can attach segmentation to the input live audio buffer. Useful for deterministic checkpoints or manual boundary control while processing through one streaming pipeline.

**Modes:** `'off'` (default — stream continuously) | `'auto'` (policy-driven checkpoints) | `'manual'` (external boundary control).

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `continuous_frames` | ✅ **Default** | Fixed-interval checkpoints; `checkpointIntervalMs: 1000` |
| `speech_energy_silence` | ✅ | Silence-based boundaries on the live stream |
| Text evaluators | ❌ | Audio-domain input only |

```ts
const pipeline = await denoiser.enhance(inputBuf.bufferId, outputBuf.bufferId, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'continuous_frames', checkpointIntervalMs: 1000 },
  },
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Memory planning: [memory-and-models.md](memory-and-models.md). Offline path: [enhancement-offline.md](enhancement-offline.md#segmentation-optional).

## Models

Same packs as offline — see [enhancement-offline.md — Models](enhancement-offline.md#models).

## API reference

Signatures from **`react-native-sherpa-onnx/enhancement`**.

### `detectEnhancementModel(source, options?)`

Same as offline. Unified detection: [model-detect.md](model-detect.md).

```ts
function detectEnhancementModel(
  source: FileSource,
  options?: {
    modelType?: EnhancementModelType;
    assetName?: string;
  }
): Promise<EnhancementDetectModelResult>;
```

```ts
const det = await detectEnhancementModel(
  { kind: 'fs', path: '/absolute/path/to/sherpa-onnx-speech-enhancement-gtcrn' },
  { modelType: 'auto' }
);
if (!det.success) throw new Error(det.error ?? 'Enhancement detection failed');
```

### `createStreamingEnhancement(options)`

Creates an online `StreamingEnhancementEngine`.

```ts
function createStreamingEnhancement(
  options: EnhancementInitializeOptions
): Promise<StreamingEnhancementEngine>;
```

```ts
const denoiser = await createStreamingEnhancement({
  modelSource: { kind: 'fs', path: '/absolute/path/to/model-dir' },
  modelType: 'auto',
});
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |

An option value that is not usable rejects with `ENHANCEMENT_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, or a value of the wrong type. So does a `modelType` other than `gtcrn`, `dpdfnet` or `voxlock` (or `'auto'`), a custom init without `modelType` or `customConfig` (or with required paths missing in it), and an `initMode` other than `'auto'` / `'custom'`. With `initMode: 'auto'`, `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `ENHANCEMENT_INIT_FAILED`, `ENHANCEMENT_PROVIDER_FAILED` or `ENHANCEMENT_OUT_OF_MEMORY`.

Initializing an instance id that already exists (native module level) first resolves the new options completely; an invalid option or a model that is not found rejects and leaves the running engine untouched. Then it stops the streaming pipeline of the id, waits for running uses of the engine to end, releases the engine and only then loads the new one, so two copies of the model never coexist. When the load fails the id stays registered but has no engine: every call on it rejects with `ENHANCEMENT_INSTANCE_NOT_FOUND`, the same on both platforms, until an init succeeds or the instance is destroyed. A second init of the same id while one runs rejects with `ENHANCEMENT_INSTANCE_BUSY`. Any init, a first one too, waits up to 10 s for a running use of the old engine to end, and for the release of a destroyed instance's engine that is still in use (a destroy resolves at once and the engine is freed when its last use ends); when that wait times out the init rejects with `ENHANCEMENT_INSTANCE_BUSY` and nothing is released or loaded. A destroy never waits and is never busy. Model loads of one engine registry run one at a time (one load lock per registry, which bounds the peak memory of parallel inits); the offline and the streaming engines of a feature are separate registries with a lock each, so an offline and a streaming init can load side by side.

**Re-init and destroy while a run is going on.** A re-init or a destroy stops the live pipeline of the id first (it ends as `stopped`). A stream call (`feed`, `flush`, `reset`) has no cancel hook, so a run that is already going on is not cancelled: it finishes on its engine lease and rejects or resolves as it would have. A destroy resolves at once (the engine is freed when that run ends); a re-init waits for the run (at most 10 s) and rejects with `ENHANCEMENT_INSTANCE_BUSY` when it takes longer, leaving the engine as it was.

### `denoiser.enhance(inputBuffer, outputBuffer, options?)`

Starts a native worker that denoises live input into live output.

```ts
enhance(
  inputBufferId: string,
  outputBufferId: string,
  options?: StreamingEnhancementEnhanceOptions
): Promise<EnhancementPipelineHandle>;
```

```ts
const pipeline = await denoiser.enhance(inputBuf.bufferId, outputBuf.bufferId);
```

### `denoiser.setVoiceSample(buffer)`

Locks a VoxLock engine to the speaker in the clip. Narrow with `modelType === 'voxlock'`.

```ts
setVoiceSample(buffer: OfflineAudioBufferIdSource): Promise<void>;
```

A clip shorter than the model requires after resample rejects `ENHANCEMENT_INVALID_ARGUMENT`; an engine failure rejects `ENHANCEMENT_PROVIDER_FAILED` (provider other than cpu), `ENHANCEMENT_OUT_OF_MEMORY` or `ENHANCEMENT_FAILED`.

```ts
if (denoiser.modelType === 'voxlock') {
  await denoiser.setVoiceSample(voiceBuf);
}
```

### `denoiser.getSampleRate()`

Model output sample rate.

```ts
const sr = await denoiser.getSampleRate();
```

### `denoiser.getFrameShiftInSamples()`

Native frame shift in samples.

```ts
const shift = await denoiser.getFrameShiftInSamples();
```

### `denoiser.destroy()`

Frees the native online denoiser. A destroy never waits and is never busy: the id is gone at once (a new call on it rejects with `ENHANCEMENT_INSTANCE_NOT_FOUND`), the streaming pipeline of the engine ends as `stopped`, a chunk that is already being processed finishes on its engine, and the engine is released when the last such run ends. Destroying an unknown id resolves.

```ts
await denoiser.destroy();
```

### Pipeline handle (`EnhancementPipelineHandle`)

Same `stop` / `flush` / `reset` / `getStatus` / `completed` as other streaming pipelines — [streaming-pipelines-overview.md](streaming-pipelines-overview.md). Adds the online denoiser `instanceId`. A second `enhance` on the same engine stops the running pipeline, whose `completed` resolves with `reason: 'stopped'`, and then starts. `completed` resolves with `reason: 'outputFinalized'` when the live output is finalized while the pipeline runs.

```ts
const pipeline = await denoiser.enhance(inputBuf, outputBuf);
const status = await pipeline.getStatus();
await pipeline.flush();
await pipeline.stop();
await pipeline.completed;
```

---

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Mic/file live ingestion | `LiveAudioBuffer` (`live_*`) | Input live buffer remains in recording state while pipeline runs. |
| Pre-existing live chain | `LiveAudioBuffer` (`live_*`) | Can receive audio from upstream live append or ingest handles. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Clean live output | `LiveAudioBuffer` (`live_*`) | Output remains consumable while enhancement is active. |
| Streaming STT | `LiveAudioBuffer` (`live_*`) | Common denoise-first streaming transcription chain. |
| Live playback/finalize | `PcmPlayer` or finalize to offline buffer | Optional playback/export path after pipeline run. |

```mermaid
flowchart LR
  A[LiveAudioBuffer noisy] --> B[createStreamingEnhancement().enhance]
  B --> C[LiveAudioBuffer clean]
  C --> D[Streaming STT or live playback]
```

More end-to-end patterns: [feature-pipelines.md#enhancement-streaming-patterns](feature-pipelines.md#enhancement-streaming-patterns).

## JS Events

No pipeline-level JS event callbacks. Observe the output live audio buffer:

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onFramesAppended` | live-audio chunk notify (scalars) | denoised frames written to `audioOut` | set on `createEmptyLiveAudioBuffer`; **no PCM on the event** — metadata only (`frameCount`, `totalSamplesWritten`, …) |
| `onSegment` | `LiveAudioBufferSegmentEvent` (notify scalars) | speech segment committed when live segmentation is on | **notify + pull**; map with `liveAudioNotifyToSpeechSegment` or pull SegmentMeta via segmentbuffer |

Feature live overload `enhance(..., { onSegment })` takes a product `SpeechSegment` (already mapped from the notify). Canonical detail: [audiobuffer-streaming](audiobuffer-streaming.md#live-buffer-callbacks-onframesappended-vs-onsegment).

```ts
const audioOut = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  onFramesAppended: (e) => {
    // cheap: enough for meters / progress (no PCM materialize on the bridge)
    console.log(e.frameCount, e.totalSamplesWritten, e.appendKind);
  },
  onSegment: (e) => {
    // cheap: enough for UI timing / count
    console.log(`#${e.segmentIndex}`, e.startSample, e.endSample);
  },
});
```

## Types

### Core streaming enhancement types (`react-native-sherpa-onnx/enhancement`)

| Type | Description |
| --- | --- |
| `EnhancementModelType` | `'gtcrn' \| 'dpdfnet' \| 'voxlock' \| 'auto'` |
| `ENHANCEMENT_MODEL_TYPES` | Readonly runtime list including `'auto'` |
| `StreamingEnhancementEnhanceOptions` | `{ segmentation?: EnhanceSegmentationConfig }` |
| `StreamingEnhancementEngine` | Union of `StreamingEnhancementEngineOf<F>` |
| `StreamingEnhancementEngineOf<F>` | Family-typed online engine |
| `StreamingEnhancementEngineForInit<O>` | Maps `createStreamingEnhancement({ modelType })` onto `StreamingEnhancementEngineOf` |
| `EnhancementPipelineHandle` | `StreamingPipelineHandle` plus online denoiser `instanceId` |
| `EnhancementDetectModelResult` | Return of `detectEnhancementModel()` |

### Related pipeline types

| Type | Description |
| --- | --- |
| `StreamingPipelineHandle` | Generic pipeline control: `stop`, `flush`, `reset`, `getStatus`, `completed` |
| `StreamingPipelineStatus` | `{ pipelineId, isRunning, chunksProcessed, unitsRead, unitsWritten, error, errorCode?, errorProvider?, errorBuffer? }` |
| `StreamingPipelineCompletion` | Settles when the worker fully stops |

Offline types (`EnhancementEngine`, `EnhancementInitializeOptions`, `EnhanceOptions`, `EnhancementResult`): [enhancement-offline.md](enhancement-offline.md#types).

---

## Error codes

| Error code | Explanation |
| --- | --- |
| `ENHANCEMENT_DETECT_FAILED` | Model detection failed or returned no usable result. |
| `ENHANCEMENT_INIT_FAILED` | The offline or streaming model could not be found, detected or loaded. `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `ENHANCEMENT_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `ENHANCEMENT_INVALID_ARGUMENT` | A blank `instanceId`, or an init option that is not usable (wrong type, not whole, not finite, unknown `modelType` or `initMode`, required custom paths missing). |
| `ENHANCEMENT_INSTANCE_NOT_FOUND` | No usable engine for the instance id: never initialized, destroyed, or its re-init failed. |
| `ENHANCEMENT_INSTANCE_BUSY` | An init of the same instance id already runs, or a running use of its engine (or the release of a destroyed instance's engine) did not end within 10 s, for an init of any kind, a first one too; the engine is unchanged and still usable, try again later. A destroy is never busy. |
| `ENHANCEMENT_FAILED` | Offline or streaming enhancement runtime failure, or the engine could not prepare a VoxLock voice sample (`setVoiceSample`). |
| `ENHANCEMENT_BUFFER_NOT_FOUND` | Referenced audio buffer id was not found (missing or already released). A live buffer id passed to streaming `enhance` that is empty, unknown or already released uses the same code (both platforms). |
| `AUDIO_BUFFER_INVALIDATED` | The input live audio buffer was moved into an offline buffer before the pipeline could start; the start rejects and nothing runs. `completed` rejects with it too when the input is released while it still records (the pipeline ends instead of waiting). |
| `ENHANCEMENT_BUFFER_NOT_RECORDING` | The live input or output buffer passed to streaming `enhance` is already finalized (both platforms); nothing starts. |
| `ENHANCEMENT_PIPELINE_ALREADY_RUNNING` | A running pipeline of this engine did not stop in time to be replaced (the new start does not run). |
| `ENHANCEMENT_BUFFER_KIND_MISMATCH` | Buffer kind does not match the expected offline contract; nothing starts. The native streaming start answers it for a buffer id of another kind; the typed `enhance` overload routes an offline audio buffer to the offline path, so it does not reach this check. |
| `ENHANCEMENT_SAMPLE_RATE_MISMATCH` | The live input buffer's sample rate differs from the model's (both platforms); nothing starts. |
| `ENHANCEMENT_BUFFER_EMPTY` | Input offline buffer contains no samples. |
| `ENHANCEMENT_OUTPUT_NOT_EMPTY` | Offline output buffer must be empty before `enhance(...)`. |
| `ENHANCEMENT_OUT_OF_MEMORY` | Not enough memory to load the model, or for offline enhancement paths; a streaming pipeline that hits it stops and `completed` rejects with this `code`. Prefer streaming enhancement for large inputs, or chunk offline work with the segmentation engine ([segmentation-engine.md](./segmentation-engine.md)). Native reject text references the same doc path. |
| `PIPELINE_NOT_FOUND` | The id never belonged to a pipeline. On a pipeline that already completed or was stopped, stop, flush and status resolve (status with its final state), while reset rejects with `PIPELINE_NOT_RUNNING`; flush and reset reject with the error code of a pipeline that failed. |
| `PIPELINE_FLUSH_FAILED` | `flush()` failed for the running pipeline. |
| `PIPELINE_RESET_FAILED` | `reset()` failed for the running pipeline. |

---

## Platform notes

- **Android / iOS:** shared C-API wrapper (`EnhancementWrapper` / `OnlineEnhancementWrapper` in `android/src/main/cpp/enhancement/`). Android JNI and iOS bridges call the same core; there is no Kotlin AAR denoiser.

---

## Live overload on offline enhancement (restricted)

> Mandatory `segmentation.policy`. Commit-only — no partials.

The offline enhancement engine can drive a live pipeline directly. **Warning:** This is a restricted path. Because the offline engine is designed for monolithic processing, it is wrapped in a segmentation loop that processes fixed-size blocks (using the `continuous_frames` policy). This may introduce audible artifacts at segment boundaries.

```ts
const engine = await createEnhancement({ /* offline init */ });
const pipeline = await engine.enhance(inputBuf, outputBuf, {
  segmentation: { 
    mode: 'auto',
    policy: { evaluator: 'continuous_frames', checkpointIntervalMs: 1000 } 
  },
});

// pipeline.stop() / .flush() / .completed as usual
const completion = await pipeline.completed;
console.log(`Denoised ${completion.unitsWritten} samples`);
```

| Aspect | Live overload (`createEnhancement`) | Streaming engine (`createStreamingEnhancement`) |
| --- | --- | --- |
| Weights | Offline-optimized | Streaming-optimized |
| Boundary handling | Hard split (possible clicks) | Seamless stateful streaming |
| Latency | Per-segment (higher) | Per-frame (lower) |
| Recommendation | Use only for short segments | Preferred for live mic |

## Use case examples

<details>
<summary>Real-time denoise feeding downstream streaming STT</summary>

Start enhancement and STT on the clean live ring first, then feed noisy audio. STT partials appear while denoise is still running — await both pipelines only at stop.

```ts
import { createStreamingEnhancement } from 'react-native-sherpa-onnx/enhancement';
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

const denoiser = await createStreamingEnhancement({
  modelSource: { kind: 'fs', path: '/path/to/gtcrn' },
  modelType: 'auto',
});
const stt = await createStreamingStt({
  modelSource: { kind: 'fs', path: '/path/to/streaming-stt' },
  modelType: 'auto',
});

const sr = await denoiser.getSampleRate();
const noisyIn = await createEmptyLiveAudioBuffer({ sampleRate: sr, channelCount: 1 });
const cleanOut = await createEmptyLiveAudioBuffer({ sampleRate: sr, channelCount: 1 });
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

const enhPipe = await denoiser.enhance(noisyIn.bufferId, cleanOut.bufferId);
const sttPipe = await stt.transcribe(cleanOut, textOut, { chunkSize: 3200 });
const mic = await startMicToLiveAudioBuffer(noisyIn);

await new Promise((r) => setTimeout(r, 20_000));
await mic.stop();
await finalizeLiveAudioBuffer(noisyIn);
await enhPipe.flush();
await sttPipe.flush();
await enhPipe.completed;
await sttPipe.completed;

await stt.destroy();
await denoiser.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(cleanOut);
await releasePipelineAudioBuffer(noisyIn);
```

</details>

<details>
<summary>Ingest while enhancing, then snapshot clean audio for early playback</summary>

Denoise overlaps file ingest. After a short wait you can finalize/snapshot the clean live buffer for playback without treating enhancement as a blocking offline job.

```ts
import { createStreamingEnhancement } from 'react-native-sherpa-onnx/enhancement';
import {
  createEmptyLiveAudioBuffer,
  ingestFileToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  createOfflineAudioBufferFromLive,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm';

const denoiser = await createStreamingEnhancement({
  modelSource: { kind: 'fs', path: '/path/to/gtcrn' },
  modelType: 'auto',
});
const sr = await denoiser.getSampleRate();
const noisyIn = await createEmptyLiveAudioBuffer({ sampleRate: sr, channelCount: 1 });
const cleanOut = await createEmptyLiveAudioBuffer({ sampleRate: sr, channelCount: 1 });

const pipeline = await denoiser.enhance(noisyIn.bufferId, cleanOut.bufferId);
const ingest = await ingestFileToLiveAudioBuffer(noisyIn, { kind: 'fs', path: '/path/to/noisy.wav' });

await ingest.done;
await finalizeLiveAudioBuffer(noisyIn);
await pipeline.completed;
await finalizeLiveAudioBuffer(cleanOut);

// Default mode moves the recording: `cleanOut` is invalid afterwards.
// For several runs, convert once, then copy with createOfflineAudioBufferFromOffline.
const snapshot = await createOfflineAudioBufferFromLive(cleanOut);
const player = await createPcmPlayer(snapshot);
await player.play();

await denoiser.destroy();
await releasePipelineAudioBuffer(cleanOut);
await releasePipelineAudioBuffer(noisyIn);
```

</details>

<details>
<summary>Optional `continuous_frames` checkpoints on long live sessions</summary>

Enable auto segmentation checkpoints so long mic sessions commit enhanced audio in bounded spans while the pipeline keeps running.

```ts
const pipeline = await denoiser.enhance(noisyIn.bufferId, cleanOut.bufferId, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'continuous_frames', checkpointIntervalMs: 1000 },
  },
});
const mic = await startMicToLiveAudioBuffer(noisyIn);
// ... UI can already play/consume cleanOut ...
await mic.stop();
await finalizeLiveAudioBuffer(noisyIn);
await pipeline.completed;
```

</details>

## Example app


| ![Streaming enhancement: Streaming or Live Overload engine with model choices](./images/example/enhancement_streaming_1.png) | ![Streaming enhancement: segmentation settings and example or local audio source](./images/example/enhancement_streaming_2.png) | ![Streaming enhancement: result summary with Original and Enhanced playback](./images/example/enhancement_streaming_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Speech enhancement (streaming) screen — left: step 1, the engine mode switch (Streaming or Live Overload) with the model choices and Use model; middle: step 2, the initialized engine result, segmentation settings and the audio source buttons; right: the enhancement summary with Original and Enhanced playback and the save target.*


The monorepo example exposes **Speech enhancement (streaming)** (`example/src/screens/enhancement-streaming/EnhancementStreamingScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#speech-enhancement-streaming).

---

## See also

- [Speech enhancement (offline)](enhancement-offline.md)
- [Pipeline audio buffers — live / streaming](audiobuffer-streaming.md) · [offline](audiobuffer-offline.md)
- [Execution providers](execution-providers.md)
- [Model setup](model-setup.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
