# Speech enhancement (offline)

## Introduction

On-device batch speech denoising with a **pipeline-first** API. Reads populated noisy PCM from an offline audio buffer and writes denoised output to a second buffer; for continuous mic/file streaming use the [streaming engine](enhancement-streaming.md). The output buffer is relabelled with the model rate (`getSampleRate()`) when `enhance` writes into it, whatever rate the empty buffer was created with; the denoised audio is not resampled back to the input rate.

Import path: **`react-native-sherpa-onnx/enhancement`**.

## Quick start

All buffer parameters accept refs directly. Raw string ids are optional; malformed ids are rejected early with `AUDIO_INVALID_ARGUMENT`.

**`audioIn`** / **`audioOut`** below are the pipeline buffers from the intro (same module for both sides).

```ts
import {
  createEnhancement,
  detectEnhancementModel,
} from 'react-native-sherpa-onnx/enhancement';
import {
  createOfflineAudioBufferFromFile,
  createEmptyOfflineAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

const modelPath = { kind: 'fs', path: '/absolute/path/to/enhancement-model-dir' };

const det = await detectEnhancementModel(modelPath, { modelType: 'auto' });
if (!det.success) throw new Error(det.error ?? 'Enhancement detection failed');

const enhancement = await createEnhancement({
  modelSource: modelPath,
  modelType: 'auto',
  numThreads: 2,
  provider: 'cpu',
  debug: false,
});

try {
  const audioIn = await createOfflineAudioBufferFromFile({
    kind: 'fs',
    path: '/absolute/path/input.wav',
  });
  const sr = await enhancement.getSampleRate();
  const audioOut = await createEmptyOfflineAudioBuffer(sr);

  await enhancement.enhance(audioIn, audioOut);

  // Save denoised audio to WAV
  await saveAudioAsFile(audioOut, { kind: 'fs', path: '/absolute/path/out.wav' }, 'wav');

  // Release buffers
  await releasePipelineAudioBuffer(audioIn);
  await releasePipelineAudioBuffer(audioOut);
} finally {
  await enhancement.destroy();
}
```

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`OfflineAudioBuffer`](audiobuffer-offline.md) | Populated noisy PCM (file-backed or in-memory) |
| **Audio out** | [`OfflineAudioBuffer`](audiobuffer-offline.md) | Empty buffer; `enhance` writes denoised PCM once and sets the buffer rate to the denoiser sample rate |
| **Engine** | `EnhancementEngine` via `createEnhancement` | `enhance(audioIn, audioOut, options?)`, `getSampleRate`, `destroy`. VoxLock also has `setVoiceSample`. |

---

## Segmentation (Optional)

Long audio in one `enhance` call can exhaust device RAM. Auto mode splits the audio buffer into chunks, denoises each offline, and assembles output in order — lower peak RAM with a small quality tradeoff at boundaries.

**Modes:** `'off'` (default — whole buffer in one pass) | `'auto'` (policy-driven chunks). `'manual'` is not supported.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `speech_energy_silence` | ✅ **Default** | Silence/low-energy boundaries; natural split points |
| `continuous_frames` | ❌ | Live-only; rejected for offline segmentation (only the [live overload](#live-overload-on-offline-enhancement-offline-weights-live-consumption) uses it) |
| `speech_vad_model` | ✅ | Model-based speech cuts; pass VAD pack via policy `modelPath` |
| `speech_pyannote_segmentation` | ✅ | Pyannote speech segmentation; pass model via policy `modelPath` |
| Text evaluators | ❌ | Audio-domain input only |

```ts
const result = await engine.enhance(inBuf, outBuf, {
  segmentation: { mode: 'auto' },
  // policy defaults to speech_energy_silence
  errorRecovery: 'skip',
  maxRetriesPerSegment: 2,
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Memory planning: [memory-and-models.md](memory-and-models.md). Live path: [enhancement-streaming.md](enhancement-streaming.md#segmentation-optional).

### Keep the input's timeline (`preserveTiming`)

With segmentation the cleaned parts are joined back to back, so time between speech segments (and before the first / after the last) is dropped and the output is shorter than the input. `preserveTiming` keeps the output on the input's timeline instead, exactly as long as the input:

```ts
const result = await engine.enhance(input, audioOut, {
  segmentation: { mode: 'auto' },
  preserveTiming: { fill: 'input' }, // default; or 'silence'
});
for (const seg of result.timeline ?? []) {
  console.log(seg.inputStartUs, seg.inputEndUs, seg.outputStartSample, seg.skipped);
}
```

| Option | Default | Meaning |
| --- | --- | --- |
| `preserveTiming` | off | `true` or `{ fill?, crossfadeUs? }`. |
| `fill` | `'input'` | What fills time no segment covers (and a skipped segment): the untouched input, so room tone between sentences stays, or `'silence'`. |
| `crossfadeUs` | `10000` (10 ms) | Crossfade at each seam between a segment and fill; `0` = hard cut. Overlapping segments are crossfaded over their overlap. |

`result.timeline` is returned for every segmented run: per segment `inputStartSample` / `inputEndSample` (and `inputStartUs` / `inputEndUs`), `outputStartSample`, `numSamples` and `skipped`. With `preserveTiming`, `outputStartSample === inputStartSample`; without it the segments sit back to back.

### Cancel

Pass an `AbortSignal` as `signal`. It is checked before the call starts and before each segment and retry. A segment that is already running in native code finishes first, so a run stops at segment granularity; with `segmentation.mode: 'off'` only an abort before the start has an effect. On abort the promise rejects with an error whose `name` is `'AbortError'` and `code` is `'ORCHESTRATION_CANCELLED'` (check with `isOrchestrationCancelledError`), the SDK releases its temporary buffers and `audioOut` stays empty. If the signal aborts while the last segment runs, the call still resolves.

```ts
const controller = new AbortController();
const run = engine.enhance(inBuf, outBuf, {
  segmentation: { mode: 'auto' },
  signal: controller.signal,
});
// elsewhere: controller.abort();
```

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `gtcrn` | `*.onnx` (filename/path contains `gtcrn`) | `model` |
| `dpdfnet` | `*.onnx` (contains `dpdfnet` or `dpcrn`) | `model` |
| `voxlock` | `enroll` + `chunk` ONNX (`voxlock_enroll.onnx`, `voxlock_chunk.onnx` / `voxlock_chunk_int8.onnx`) | `enrollModel`, `chunkModel` |

Validate category: **`enhancement`**. Overview: [README — Speech Enhancement](../README.md#supported-model-types) · detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Enhancement`). Auto prefers `gtcrn` when both single-file stacks are present.

VoxLock isolates a target speaker. Until `voiceSample` / `setVoiceSample`, create auto-enrolls from the input (loudest 3s in the first 15s). The clip is a populated `OfflineAudioBuffer` — not a file path, not a `customConfig` key. After resample, native keeps the loudest 3s in the first 30s; shorter clips reject `ENHANCEMENT_INVALID_ARGUMENT`; an engine failure rejects `ENHANCEMENT_FAILED` (`ENHANCEMENT_PROVIDER_FAILED` for a streaming engine on a provider other than cpu, `ENHANCEMENT_OUT_OF_MEMORY` when memory runs out).

```ts
import { createEnhancement } from 'react-native-sherpa-onnx/enhancement';

const enhancement = await createEnhancement({
  initMode: 'custom',
  modelType: 'gtcrn',
  customConfig: {
    model: { kind: 'fs', path: '/data/models/gtcrn.onnx' },
  },
});
```

## API reference

Signatures from **`react-native-sherpa-onnx/enhancement`**.

### `detectEnhancementModel(source, options?)`

File-based detection without initializing the engine. Unified detection: [model-detect.md](model-detect.md).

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

### `createEnhancement(options)`

Creates an offline `EnhancementEngine`.

```ts
function createEnhancement(
  options: EnhancementInitializeOptions
): Promise<EnhancementEngine>;
```

```ts
const enhancement = await createEnhancement({
  modelSource: { kind: 'fs', path: '/absolute/path/to/model-dir' },
  modelType: 'auto',
  numThreads: 1,
  provider: 'cpu',
});
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |

An option value that is not usable rejects with `ENHANCEMENT_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, or a value of the wrong type. So does a `modelType` other than `gtcrn`, `dpdfnet` or `voxlock` (or `'auto'`), a custom init without `modelType` or `customConfig` (or with required paths missing in it), and an `initMode` other than `'auto'` / `'custom'`. With `initMode: 'auto'`, `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `ENHANCEMENT_INIT_FAILED`, `ENHANCEMENT_PROVIDER_FAILED` or `ENHANCEMENT_OUT_OF_MEMORY`.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `ENHANCEMENT_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `ENHANCEMENT_INSTANCE_BUSY`. Model loads of one engine registry run one at a time (one load lock per registry, which bounds the peak memory of parallel inits); the offline and the streaming engines of a feature are separate registries with a lock each, so an offline and a streaming init can load side by side.

**Re-init and destroy while a run is going on.** An enhancement run (`enhance`) has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A re-init waits for it, a destroy does not ([engine lifecycle](engine-lifecycle.md#destroy)).

### `enhancement.enhance(audioIn, audioOut, options?)`

Denoises populated `audioIn` into empty `audioOut`.

```ts
enhance(
  audioIn: OfflineAudioBufferIdSource,
  audioOut: OfflineAudioBufferIdSource,
  options?: EnhanceOptions
): Promise<EnhancementResult>;
```

```ts
const audioIn = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/tmp/noisy.wav' });
const sr = await enhancement.getSampleRate();
const audioOut = await createEmptyOfflineAudioBuffer(sr);
await enhancement.enhance(audioIn, audioOut);
```

### `enhancement.setVoiceSample(buffer)`

Locks a VoxLock engine to the speaker in the clip. Narrow with `modelType === 'voxlock'`.

```ts
setVoiceSample(buffer: OfflineAudioBufferIdSource): Promise<void>;
```

```ts
if (enhancement.modelType === 'voxlock') {
  await enhancement.setVoiceSample(voice);
}
```

### `enhancement.getSampleRate()`

Model output sample rate.

```ts
const sr = await enhancement.getSampleRate();
```

### `enhancement.destroy()`

Frees the native denoiser. A destroy never waits and is never busy: the id is gone at once (a native call on it rejects with `ENHANCEMENT_INSTANCE_NOT_FOUND`; a method of the destroyed engine object throws `ENHANCEMENT_DESTROYED` in JS), the live pipeline of the engine ends as `stopped`, a run that is already going finishes on its engine, and the engine is released when the last such run ends. Destroying an unknown id resolves.

```ts
await enhancement.destroy();
```

---

## Live overload on offline enhancement (offline weights, live consumption)

> Mandatory `segmentation.policy`. Commit-only — no partials.

The offline denoiser can drive a live pipeline directly. This is useful when you want to process a live audio stream using a monolithic offline model. A second live start on the same engine stops the running pipeline, whose `completed` resolves with `reason: 'stopped'`, and then starts. `completed` resolves with `reason: 'outputFinalized'` when the live output is finalized while the pipeline runs.

> [!WARNING]
> Because offline models are designed for whole-utterance processing, using them in live contexts via segmentation can introduce audible artifacts at segment boundaries.

```ts
const denoiser = await createEnhancement({
  modelSource: { kind: 'fs', path: '/absolute/path/to/gtcrn' },
});

const handle = await denoiser.enhance(liveAudioIn, liveAudioOut, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'continuous_frames', checkpointIntervalMs: 500 },
  },
});

// handle.stop() / .flush() / .completed as usual
const completion = await handle.completed;
console.log(`Denoised ${completion.unitsRead} samples`);
```

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| File decode path | `OfflineAudioBuffer` (`off_*`) | Typical input via `createOfflineAudioBufferFromFile(...)`. |
| Sample ingestion path | `OfflineAudioBuffer` (`off_*`) | Use `createOfflineAudioBufferFromSamples(...)` for app-owned PCM. |
| Segmented offline source | `OfflineAudioBuffer` (`off_*`) | Use `segmentation.mode: 'auto'` for large files. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Clean batch output | `OfflineAudioBuffer` (`off_*`) | `audioOut` must be empty before `enhance(...)`. |
| Offline STT | `OfflineAudioBuffer` (`off_*`) | Common denoise-before-transcribe workflow. |
| File export | `saveAudioAsFile(...)` | Persist enhanced audio for external use. |

```mermaid
flowchart LR
  A[OfflineAudioBuffer noisy] --> B[createEnhancement().enhance]
  B --> C[OfflineAudioBuffer clean]
  C --> D[Offline STT or saveAudioAsFile]
```

More end-to-end patterns: [feature-pipelines.md#enhancement-offline-patterns](feature-pipelines.md#enhancement-offline-patterns).

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `OrchestrationProgress` | start of each segment and of each retry | segmented only (`mode: 'auto'`); single-pass: none. `currentSegmentStartUs` / `currentSegmentEndUs` give the segment position in the input audio (µs) |

Shapes: [Types](#types).

```ts
await engine.enhance(audioIn, audioOut, {
  segmentation: { mode: 'auto' },
  onProgress: (p) => console.log(p.currentSegment, p.totalSegments),
});
```

Live overload uses `onSegment` only (no offline `onProgress`) — see [Live overload](#live-overload-on-offline-enhancement-offline-weights-live-consumption).

### `assertEnhancementCustomConfig(customConfig)`

```ts
function assertEnhancementCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertEnhancementCustomConfig } from 'react-native-sherpa-onnx/enhancement';
assertEnhancementCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `ENHANCEMENT_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. Use the same check for offline and streaming enhancement configurations. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

## Types

### Core enhancement types (`react-native-sherpa-onnx/enhancement`)

| Type | Description |
| --- | --- |
| `EnhancementModelType` | `'gtcrn' \| 'dpdfnet' \| 'voxlock' \| 'auto'` |
| `ENHANCEMENT_MODEL_TYPES` | Readonly runtime list including `'auto'` |
| `EnhancementConcreteModelType` | `'gtcrn' \| 'dpdfnet' \| 'voxlock'` |
| `EnhancementInitializeOptionsShared` | Shared init fields: `numThreads?`, `provider?`, `debug?` |
| `EnhancementAutoInitializeOptions` | Auto-init union (`modelSource` + `modelType`) |
| `EnhancementCustomInitializeOptions` | Custom-init union (`initMode: 'custom'`, `customConfig`) |
| `EnhancementInitializeOptions` | Auto or custom init |
| `EnhancementDetectModelResult` | Return of `detectEnhancementModel()` |
| `EnhanceSegmentationConfig` | `{ mode?: 'off' \| 'manual' \| 'auto'; policy?: SegmentationPolicy }` |
| `EnhanceOptions` | `segmentation?`, `errorRecovery?`, `maxRetriesPerSegment?`, `retryExhaustedFallback?`, `onProgress?`, `overlapSamples?`, `preserveTiming?`, `signal?` |
| `EnhancementResult` | `{ status, totalSegments, completedSegments, skippedSegments, failedSegment?, processingTimeMs, timeline? }` |
| `AudioPreserveTimingOptions` | `{ fill?: 'input' \| 'silence'; crossfadeUs? }` |
| `AudioToAudioTimelineSegment` | `{ segmentIndex, inputStartSample, inputEndSample, inputStartUs, inputEndUs, outputStartSample, numSamples, skipped }` |
| `EnhancementLivePipelineOptions` | Live overload options — mandatory `continuous_frames` policy, optional `onSegment` |
| `EnhancementEngine` | Union of `EnhancementEngineOf<F>` |
| `EnhancementEngineOf<F>` | Family-typed engine |
| `EnhancementEngineForInit<O>` | Maps `createEnhancement({ modelType })` onto `EnhancementEngineOf` |
| `EnhancementCustomConfig` | Mapped path map: `{ model }` (GTCRN/DPDFNet) or `{ enrollModel, chunkModel }` (VoxLock) |
| `EnhancementErrorCode` | Error code enum for enhancement operations |
| `OrchestrationProgress` | Shared offline progress payload (`currentSegment`, `totalSegments`, `fraction`, `currentSegmentStartUs?`, `currentSegmentEndUs?`, …) |
| `OrchestrationErrorCode`, `isOrchestrationCancelledError` | Cancel error code (`ORCHESTRATION_CANCELLED`) and a guard for it |

Streaming types (`StreamingEnhancementEngine`, `EnhancementInitializeOptions`, `EnhancementPipelineHandle`): [enhancement-streaming.md](enhancement-streaming.md#types).

### Related buffer types

| Type | Description |
| --- | --- |
| `OfflineAudioBufferIdSource` | Offline audio ref or handle passed to `enhance` |

See [audiobuffer-offline.md](audiobuffer-offline.md).

### Additional exported types

- `EnhancementAutoInitializeOptionsAuto`, `EnhancementAutoInitializeOptionsGtcrn`, `EnhancementAutoInitializeOptionsDpdfnet`, `EnhancementAutoInitializeOptionsVoxlock` — Auto-detect initialization variants for an inferred family, GTCRN, DPDFNet, and VoxLock.
- `EnhancementCustomConfigByModelType`, `EnhancementCustomPathKey` — Per-family explicit enhancement file layouts and their file field names.
- `GtcrnDpdfnetCustomConfig`, `VoxLockCustomConfig` — Explicit file layouts for GTCRN/DPDFNet and VoxLock, respectively.
- `OrchestrationCancelledError` — The `AbortError` recognized by `isOrchestrationCancelledError` with code `ORCHESTRATION_CANCELLED`.

---

## Error codes

| Error code | Explanation |
| --- | --- |
| `ENHANCEMENT_DETECT_FAILED` | Model detection failed or returned no usable result. |
| `ENHANCEMENT_INIT_FAILED` | The model could not be found, detected or loaded. `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `ENHANCEMENT_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `ENHANCEMENT_FAILED` | Generic runtime failure during enhancement, or the engine could not prepare a VoxLock voice sample (`setVoiceSample`). |
| `ENHANCEMENT_INVALID_ARGUMENT` | A blank `instanceId`, an init option that is not usable (wrong type, not whole, not finite, unknown `modelType` or `initMode`, required custom paths missing), a live/offline overload mismatch, or a `setVoiceSample` clip shorter than the model requires after resample. |
| `ENHANCEMENT_INSTANCE_NOT_FOUND` | No usable engine for the `instanceId`: never initialized, destroyed natively, or its re-init failed. A method of an engine object after its own `destroy()` throws `ENHANCEMENT_DESTROYED` in JS instead (no native call). |
| `ENHANCEMENT_INSTANCE_BUSY` | An init of the same instance id already runs, or a running use of its engine (or the release of a destroyed instance's engine) did not end within 10 s, for an init of any kind, a first one too; the engine is unchanged and still usable, try again later. A destroy is never busy. |
| `ENHANCEMENT_BUFFER_NOT_FOUND` | Input/output audio buffer id was not found (missing or already released). Live overload: a live audio or segment buffer id is unknown or released. |
| `AUDIO_BUFFER_INVALIDATED` | A live audio buffer passed to the live overload was moved into an offline buffer before the pipeline started; the start rejects and nothing runs (the buffer is reported as moved, not as not found). `completed` rejects with it too when the input is released while it still records (the pipeline ends instead of waiting). |
| `ENHANCEMENT_BUFFER_KIND_MISMATCH` | A non-offline buffer was passed to offline `enhance(...)`, or a live-overload buffer is not the required kind. |
| `ENHANCEMENT_BUFFER_NOT_RECORDING` | Live overload: the live audio input or output is not recording. |
| `ENHANCEMENT_PIPELINE_ALREADY_RUNNING` | Live overload: a running pipeline of this engine did not stop in time to be replaced (the new start does not run). |
| `ENHANCEMENT_SAMPLE_RATE_MISMATCH` | Live overload: the output sample rate differs from the input rate. |
| `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` | Live overload called without `segmentation`, or without `attachedSegmentationEngineId` / `segmentLiveBufferId`. |
| `SEGMENTATION_BUFFER_NOT_RECORDING` | Live overload with `segmentation.mode: 'auto'`: the live input is already finalized when the segmentation engine attaches. |
| `ENHANCEMENT_BUFFER_EMPTY` | Input offline buffer contains no samples. |
| `ENHANCEMENT_OUTPUT_NOT_EMPTY` | Output buffer must be empty before calling `enhance(...)`; a buffer that maps a file is refused too (the output is an in-memory buffer). |
| `ORCHESTRATION_CANCELLED` | `signal` aborted; `name` is `'AbortError'`. |
| `ENHANCEMENT_OUT_OF_MEMORY` | Not enough memory for offline enhancement. Use streaming enhancement for large inputs, or chunk offline work with the segmentation engine ([segmentation-engine.md](./segmentation-engine.md)). Native reject text references the same doc path. |
| `ENHANCEMENT_DESTROYED` | The streaming enhancement instance was used after `destroy()`. |
| `ENHANCEMENT_DESTROY_FAILED` | The native release failed unexpectedly. On both platforms, a destroy that runs out of memory rejects with `ENHANCEMENT_OUT_OF_MEMORY`. |
| `ENHANCEMENT_INVALID_SEGMENTATION` | `segmentation` is not valid for this call. |

For streaming and live-pipeline errors (`ENHANCEMENT_*`, `PIPELINE_*`), see [enhancement-streaming.md](enhancement-streaming.md).

---

## Use case examples

<details>
<summary>Denoise a long recording with segmented offline processing</summary>

Use auto segmentation so long noisy files enhance in bounded spans, then export the clean WAV.

```ts
import { createEnhancement } from 'react-native-sherpa-onnx/enhancement';
import {
  createOfflineAudioBufferFromFile,
  createEmptyOfflineAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

const engine = await createEnhancement({
  modelSource: { kind: 'fs', path: '/path/to/gtcrn' },
  modelType: 'gtcrn',
});
const inBuf = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/noisy-long.wav' });
const outBuf = await createEmptyOfflineAudioBuffer(await engine.getSampleRate());

try {
  await engine.enhance(inBuf, outBuf, {
    segmentation: { mode: 'auto' },
    errorRecovery: 'skip',
    onProgress: (p) => console.log(p.currentSegment, p.totalSegments),
  });
  await saveAudioAsFile(outBuf, { kind: 'fs', path: '/path/to/clean.wav' }, 'wav');
} finally {
  await releasePipelineAudioBuffer(inBuf);
  await releasePipelineAudioBuffer(outBuf);
  await engine.destroy();
}
```

</details>

<details>
<summary>Single-pass enhancement for short clips</summary>

For short utterances, enhance without segmentation — one offline pass into an empty output buffer.

```ts
import { createEnhancement } from 'react-native-sherpa-onnx/enhancement';
import {
  createOfflineAudioBufferFromFile,
  createEmptyOfflineAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

const engine = await createEnhancement({
  modelSource: { kind: 'fs', path: '/path/to/gtcrn' },
  modelType: 'auto',
});
const inBuf = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/short.wav' });
const outBuf = await createEmptyOfflineAudioBuffer(await engine.getSampleRate());
await engine.enhance(inBuf, outBuf);
await releasePipelineAudioBuffer(inBuf);
await releasePipelineAudioBuffer(outBuf);
await engine.destroy();
```

</details>

<details>
<summary>A/B play original vs enhanced</summary>

Keep both buffer ids and create two PCM players so the user can compare noisy input against the enhanced output.

```ts
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm';

await engine.enhance(inBuf, outBuf);
const originalPlayer = await createPcmPlayer(inBuf);
const cleanPlayer = await createPcmPlayer(outBuf);
await originalPlayer.play();
// ... later
await cleanPlayer.play();
```

</details>

## Example app


| ![Offline enhancement: model list with Use model button](./images/example/enhancement_offline_1.png) | ![Offline enhancement: loaded buffer, segmentation settings and Run enhancement](./images/example/enhancement_offline_2.png) | ![Offline enhancement: result summary with Original and Enhanced playback](./images/example/enhancement_offline_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Speech enhancement (offline) screen — left: step 1, choosing and initializing a denoising model; middle: step 2, the loaded audio buffer with auto segmentation settings and the Run enhancement button; right: the enhancement summary with Original and Enhanced playback and the save target.*


The monorepo example exposes **Speech enhancement (offline)** (`example/src/screens/enhancement/EnhancementScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#speech-enhancement-offline).

---

## Platform notes

- **Android / iOS:** shared C-API wrapper (`EnhancementWrapper` in `android/src/main/cpp/enhancement/`). Android JNI and iOS bridges call the same core; there is no Kotlin AAR denoiser.

## See also

- [Speech enhancement (streaming / live)](enhancement-streaming.md)
- [STT offline (buffer patterns)](stt-offline.md)
- [TTS offline](tts-offline.md)
- [Pipeline audio buffers — offline](audiobuffer-offline.md) · [live / streaming](audiobuffer-streaming.md)
- [Execution providers](execution-providers.md)
- [Model setup](model-setup.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
