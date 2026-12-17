# Source separation (offline)

**Status:** Android ✅ · iOS ✅ · Example app ✅

## Introduction

On-device **batch** source separation (vocals vs accompaniment) with a **pipeline-first** API. Supported model families: **Spleeter** and **UVR**. Stem order: `[0]=vocals`, `[1]=accompaniment` (UVR: non-vocals). Constants: `SEPARATION_STEM_LABELS`. For live overload (same offline weights on live buffers), see [separation-live.md](separation-live.md).

Import path: **`react-native-sherpa-onnx/separation`**.

**MVP output format:** Multi-channel stems from the native engine are **downmixed to mono** when written into each output buffer. Stereo/multi-channel output buffers are planned for a later release.

**Segmentation:** `segmentation.mode: 'off'` (default) runs one batch pass; `'auto'` splits input via the [segmentation engine](segmentation-engine.md) and separates each chunk (recommended for long mixes to reduce OOM risk). `'manual'` is not supported offline.

For **offline STT / enhancement** composition with pipeline buffers, see [stt-offline.md](stt-offline.md) and [enhancement-offline.md](enhancement-offline.md).

Stems are always produced at the model rate from **`getSampleRate()`** (often `44100` for UVR/Spleeter packs); the engine resamples the input mix to that rate and the stems are not resampled back. With `segmentation.mode: 'off'`, `separate()` labels each output buffer with the model rate and one channel, whatever rate the empty buffer was created with. With `'auto'` the input must already be at the model rate and the output buffers must be created at it (`createEmptyOfflineAudioBuffer(await sep.getSampleRate())`); a differently labelled buffer is rejected when the segments are joined. Create the output buffers at the model rate in both modes.

## Quick start

All buffer parameters accept refs directly. Raw string ids are optional; malformed ids are rejected early with `AUDIO_INVALID_ARGUMENT` or `SEPARATION_INVALID_ARGUMENT`.

```ts
import {
  createSeparation,
  detectSeparationModel,
} from 'react-native-sherpa-onnx/separation';
import {
  createOfflineAudioBufferFromFile,
  createEmptyOfflineAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

const modelPath = { kind: 'fs', path: '/absolute/path/to/separation-model-dir' };

const det = await detectSeparationModel(modelPath, { modelType: 'auto' });
if (!det.success) throw new Error(det.error ?? 'Separation detection failed');

const sep = await createSeparation({
  modelSource: modelPath,
  modelType: (det.modelType as 'spleeter' | 'uvr') ?? 'auto',
  numThreads: 2,
  provider: 'cpu',
});

try {
  const mixed = await createOfflineAudioBufferFromFile({
    kind: 'fs',
    path: '/absolute/path/mix.wav',
  });
  const sr = await sep.getSampleRate();
  const numStems = await sep.getNumStems(); // typically 2
  const [vocalsOut, accompOut] = Array.from({ length: numStems }, () =>
    createEmptyOfflineAudioBuffer(sr)
  );

  const result = await sep.separate(mixed, [vocalsOut, accompOut]);
  console.log(result.status, result.processingTimeMs); // 'complete'

  await saveAudioAsFile(vocalsOut, { kind: 'fs', path: '/absolute/path/vocals.wav' }, 'wav');
  await saveAudioAsFile(accompOut, { kind: 'fs', path: '/absolute/path/accompaniment.wav' }, 'wav');

  await releasePipelineAudioBuffer(mixed);
  await releasePipelineAudioBuffer(vocalsOut);
  await releasePipelineAudioBuffer(accompOut);
} finally {
  await sep.destroy();
}
```

---

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`OfflineAudioBuffer`](audiobuffer-offline.md) | Mono mixed PCM (file-backed or in-memory) |
| **Audio out × N** | [`OfflineAudioBuffer`](audiobuffer-offline.md) × N | N empty buffers at `getSampleRate()`; MVP writes **mono-downmixed** stems |
| **Engine** | `SeparationEngine` via `createSeparation` | `separate`, `getSampleRate`, `getNumStems`, `destroy` |

## Segmentation (Optional)

Offline batch separation can exceed mobile memory on long mixes (**OOM**). Auto mode splits input audio into bounded chunks, separates all N stems per chunk in sync, and assembles each stem output in order — lower peak RAM with a small quality tradeoff at segment boundaries.

**Modes:** `'off'` (default — one full pass) | `'auto'` (policy-driven chunks). `'manual'` is not supported.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `speech_energy_silence` | ✅ **Default** | Energy / silence cuts; set `maxSegmentMs` as hard cap for mixed music |
| `speech_vad_model` | ✅ | Model-based speech cuts; pass VAD pack via policy `modelPath` |
| Text evaluators | ❌ | Audio-domain separation does not use text policies |

```ts
const result = await sep.separate(mixed, [vocalsOut, accompOut], {
  segmentation: { mode: 'auto' },
  errorRecovery: 'skip',
  maxRetriesPerSegment: 2,
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Live path: [separation-live.md](separation-live.md#segmentation-mandatory).

### Cancel

Pass an `AbortSignal` as `signal`. It is checked before the call starts and before each segment and retry. A segment that is already running in native code finishes first, so a run stops at segment granularity; with `segmentation.mode: 'off'` only an abort before the start has an effect. Upstream sherpa-onnx reports the progress of a pass but ignores what the progress callback returns, so a pass in native code cannot be cancelled; to be able to stop a long mix sooner, use `segmentation.mode: 'auto'` with a `maxSegmentMs` cap. On abort the promise rejects with an error whose `name` is `'AbortError'` and `code` is `'ORCHESTRATION_CANCELLED'` (check with `isOrchestrationCancelledError`), the SDK releases its temporary buffers and the `audioOuts` stays empty. If the signal aborts while the last segment runs, the call still resolves.

```ts
const controller = new AbortController();
const run = sep.separate(mixed, [vocalsOut, accompOut], {
  segmentation: { mode: 'auto' },
  signal: controller.signal,
});
// elsewhere: controller.abort();
```

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `spleeter` | `vocals` + `accompaniment` ONNX paths | `vocals`, `accompaniment` |
| `uvr` | single `model` ONNX path | `model` |

Validate category: **`separation`**. Overview: [README — Source Separation](../README.md#supported-model-types) · detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Separation`).

```ts
import { createSeparation } from 'react-native-sherpa-onnx/separation';

const sep = await createSeparation({
  initMode: 'custom',
  modelType: 'uvr',
  customConfig: {
    model: { kind: 'fs', path: '/data/models/UVR-MDX-NET-Inst_1.onnx' },
  },
});
```

## API reference

### `detectSeparationModel(source, options?)`

Inspects a model directory or asset pack for Spleeter vs UVR layout **without** loading the separation engine or running inference. Always offline — `isStreaming` is `false`. For `FileSource` resolution problems, the promise can reject with `FILEIO_*` errors before native detection runs.

```ts
function detectSeparationModel(
  source: FileSource,
  options?: {
    modelType?: SeparationModelType;
    assetName?: string;
  }
): Promise<SeparationDetectModelResult>;
```

```ts
const det = await detectSeparationModel(
  { kind: 'fs', path: '/absolute/path/to/sherpa-onnx-spleeter-2stems' },
  { modelType: 'auto' }
);
console.log(det.success, det.modelType, det.paths?.vocals, det.paths?.accompaniment);
```

### `createSeparation(options)`

Creates an instance-scoped offline separation engine and loads the native `OfflineSourceSeparation` model. Throws if native initialization fails (`Separation initialization failed: …`). Each engine gets a unique `instanceId`; call **`destroy()`** when done.

```ts
function createSeparation(
  options: SeparationInitializeOptions
): Promise<SeparationEngine>;
```

```ts
const sep = await createSeparation({
  modelSource: { kind: 'fs', path: '/absolute/path/to/uvr-model-dir' },
  modelType: 'auto',
  numThreads: 2,
  debug: false,
});
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |

An option value that is not usable rejects with `SEPARATION_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, or a value of the wrong type. So does a `modelType` other than `spleeter` or `uvr` (or `'auto'`), a custom init without `modelType` or `customConfig` (or with required paths missing in it), and an `initMode` other than `'auto'` / `'custom'`. With `initMode: 'auto'`, `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `SEPARATION_INIT_FAILED`, `SEPARATION_PROVIDER_FAILED` or `SEPARATION_OUT_OF_MEMORY`.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `SEPARATION_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `SEPARATION_INSTANCE_BUSY`. Model loads of one engine registry run one at a time (one load lock per registry, which bounds the peak memory of parallel inits); the offline and the streaming engines of a feature are separate registries with a lock each, so an offline and a streaming init can load side by side.

**Re-init and destroy while a run is going on.** A separation run (`separate`) has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A re-init waits for it, a destroy does not ([engine lifecycle](engine-lifecycle.md#destroy)).

### `sep.separate(audioIn, audioOuts, options?)`

Runs batch source separation: reads mono PCM from **`audioIn`**, writes one mono-downmixed stem into each empty output buffer. `audioOuts.length` must equal **`getNumStems()`** (typically `2`); all outputs must be empty `off_*` buffers.

```ts
separate(
  audioIn: OfflineAudioBufferIdSource,
  audioOuts: readonly OfflineAudioBufferIdSource[],
  options?: SeparateOptions
): Promise<SeparationResult>;
```

```ts
const result = await sep.separate(mixed, [vocals, accomp]);
// result.status === 'complete', result.totalSegments === 1 (mode 'off')
```

`options.onProgress` reports progress: per upstream chunk inside a single pass (`mode: 'off'`), per segment with segmentation (see [JS Events](#js-events)). `options.signal` cancels between segments only; a native pass cannot be stopped (see [Cancel](#cancel)).

Live overload signature (`Live` → `SeparationPipelineHandle`): [separation-live.md](separation-live.md).

### `sep.getSampleRate()`

Returns the native engine's output sample rate (Hz) for creating empty output buffers.

```ts
getSampleRate(): Promise<number>;
```

```ts
const sr = await sep.getSampleRate();
const out = createEmptyOfflineAudioBuffer(sr);
```

### `sep.getNumStems()`

Returns how many stem output buffers **`separate()`** expects (typically `2`: vocals + accompaniment).

```ts
getNumStems(): Promise<number>;
```

```ts
const n = await sep.getNumStems();
```

### `sep.destroy()`

Releases the native separation instance and unloads model weights from memory. A destroy never waits and is never busy: the id is gone at once (a native call on it rejects with `SEPARATION_INSTANCE_NOT_FOUND`; a method of the destroyed engine object throws `SEPARATION_DESTROYED` in JS), the live pipeline of the engine ends as `stopped`, a separation that is already running finishes on its engine, and the engine is released when the last such run ends. Destroying an unknown id resolves.

```ts
destroy(): Promise<void>;
```

```ts
await sep.destroy();
```

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| File decode path | `OfflineAudioBuffer` (`off_*`) | Mixed track via `createOfflineAudioBufferFromFile(...)`. |
| Sample ingestion path | `OfflineAudioBuffer` (`off_*`) | App-owned PCM via `createOfflineAudioBufferFromSamples(...)`. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Isolated vocals | `OfflineAudioBuffer` (`off_*`) | Stem `[0]` from `separate(...)`. |
| Isolated accompaniment | `OfflineAudioBuffer` (`off_*`) | Stem `[1]` from `separate(...)`. |
| Offline STT on vocals | `OfflineAudioBuffer` (`off_*`) | Common separate-then-transcribe workflow. |
| File export | `saveAudioAsFile(...)` | One WAV per stem. |

```mermaid
flowchart LR
  A[OfflineAudioBuffer mix] --> B[createSeparation().separate]
  B --> C[OfflineAudioBuffer vocals]
  B --> D[OfflineAudioBuffer accompaniment]
  C --> E[Offline STT or saveAudioAsFile]
  D --> F[saveAudioAsFile]
```


## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `OrchestrationProgress` | `mode: 'auto'`: start of each segment and of each retry; `mode: 'off'`: at the start, about once per percent while the model runs, and at the end | segmented (`mode: 'auto'`): per segment; `currentSegmentStartUs` / `currentSegmentEndUs` give the segment position in the input audio (µs). Single pass (`mode: 'off'`): once at the start (`fraction: 0`), then while the model runs about one event per percent (`currentSegment` / `totalSegments` are upstream's chunk counts), then once at the end (`fraction: 1`) |

Shapes: [Types](#types).

```ts
const result = await sep.separate(mixed, [vocalsOut, accompOut], {
  segmentation: { mode: 'auto' },
  onProgress: (p) => console.log(`${p.currentSegment + 1}/${p.totalSegments}`),
});
```

**Progress inside one pass.** With `segmentation.mode: 'off'` the model runs in one native call and `onProgress` follows upstream's chunk progress: UVR reports per chunk, Spleeter per 512-frame chunk. `currentSegment` / `totalSegments` count these chunks (not audio segments) and `fraction` never goes back; events come at most about once per percent. Chunk events stay below `fraction: 1`; the final event with `fraction: 1` follows when the call finishes. In this mode `currentSegment` / `totalSegments` change within a run: the start event is `0/1`, chunk events are `k/N`, and the end event is `N/N`. On iOS the last chunk events can arrive after the native call has resolved; the SDK drops those, and the final event always comes last.

```ts
await sep.separate(mixed, [vocalsOut, accompOut], {
  onProgress: (p) => console.log(`${(p.fraction * 100).toFixed(0)}%`),
});
```

The pass itself cannot be cancelled: upstream ignores the progress callback's return value (see [Cancel](#cancel)). To stop a long mix between parts, or to bound the memory of one pass, use `segmentation.mode: 'auto'` and cap the parts with `maxSegmentMs` (music rarely has the silences the default policy cuts at), plus `overlapSamples` to hide the seams. Then `onProgress` reports per part:

```ts
await sep.separate(mixed, [vocalsOut, accompOut], {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'speech_energy_silence', maxSegmentMs: 30_000 },
  },
  overlapSamples: 44_100,
  onProgress: (p) => console.log(p.fraction, p.currentSegmentStartUs),
});
```

`preserveTiming` keeps every stem on the input's timeline (same length as the input; `result.timeline` says where each segment is). Time no segment covers is filled in **every** stem: `fill: 'input'` (default) puts the untouched mix there, `fill: 'silence'` keeps the stems separable. Seams are crossfaded (`crossfadeUs`, default `10000`, 10 ms). Details: [enhancement-offline.md — Keep the input's timeline](enhancement-offline.md#keep-the-inputs-timeline-preservetiming).

Live overload uses `onSegment` only (no offline `onProgress`) — see [separation-live.md](separation-live.md#js-events).

### `assertSeparationCustomConfig(customConfig)`

```ts
function assertSeparationCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertSeparationCustomConfig } from 'react-native-sherpa-onnx/separation';
assertSeparationCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `SEPARATION_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

## Types

### Core separation types (`react-native-sherpa-onnx/separation`)

| Type | Description |
| --- | --- |
| `SeparationModelType` | `SeparationConcreteModelType \| 'auto'` |
| `SeparationConcreteModelType` | `'spleeter' \| 'uvr'` |
| `SEPARATION_MODEL_TYPES` | Readonly runtime list of every `SeparationModelType` (`'auto'` last) |
| `SeparationDetectModelResult` | Return of `detectSeparationModel()` |
| `SeparationInitializeOptions` | Auto or custom init union for `createSeparation` |
| `SeparationInitializeOptionsShared` | Shared fields: `numThreads?`, `provider?`, `debug?` |
| `SeparateOptions` | Optional segmentation, `errorRecovery`, `maxRetriesPerSegment`, `onProgress`, `overlapSamples`, `preserveTiming`, `signal` |
| `SeparateSegmentationConfig` | `{ mode?: 'off' \| 'auto'; policy?: SegmentationPolicy }` |
| `SeparationResult` | `{ status, totalSegments, completedSegments, skippedSegments, failedSegment?, processingTimeMs, timeline? }` |
| `SeparationStemIndex` | `0 \| 1` |
| `SEPARATION_STEM_LABELS` | `['vocals', 'accompaniment']` — index labels for the two-stem MVP |
| `SeparationEngine` | `separate` (offline / live), `getSampleRate`, `getNumStems`, `destroy` |
| `SeparationEngineInfo` | `{ instanceId, modelType, sampleRate, numStems }` |
| `SeparationErrorCode` | Error code object |
| `OrchestrationProgress` | Shared offline progress payload (`currentSegment`, `totalSegments`, `fraction`, `currentSegmentStartUs?`, `currentSegmentEndUs?`, …) |
| `OrchestrationErrorCode`, `isOrchestrationCancelledError` | Cancel error code (`ORCHESTRATION_CANCELLED`) and a guard for it |

Live-only types (`SeparationLivePipelineOptions`, `SeparationPipelineHandle`): [separation-live.md](separation-live.md#types).

### Related buffer types

| Type | Description |
| --- | --- |
| `OfflineAudioBufferIdSource` | Offline audio ref or handle passed to `separate` |

See [audiobuffer-offline.md](audiobuffer-offline.md).

### Additional exported types

- `SeparationAutoInitializeOptions`, `SeparationCustomInitializeOptions` — Auto-detect and explicit-file separation initialization options.
- `SpleeterCustomConfig`, `UvrCustomConfig` — Explicit file layouts for Spleeter and UVR.
- `SpleeterCustomPathKey`, `UvrCustomPathKey` — File field names for Spleeter and UVR custom configurations.
- `OrchestrationCancelledError` — The `AbortError` recognized by `isOrchestrationCancelledError` with code `ORCHESTRATION_CANCELLED`.

---

## Error codes

| Error code | Explanation |
| --- | --- |
| `SEPARATION_DETECT_FAILED` | Model detection failed or returned no usable result. |
| `SEPARATION_INIT_FAILED` | The model could not be found, detected or loaded. `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `SEPARATION_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `SEPARATION_FAILED` | Generic runtime failure during separation. |
| `SEPARATION_BUFFER_NOT_FOUND` | Input/output audio buffer id was not found (missing or already released). |
| `SEPARATION_BUFFER_KIND_MISMATCH` | A non-offline buffer was passed to offline `separate(...)`. |
| `SEPARATION_BUFFER_EMPTY` | Input offline buffer contains no samples. |
| `SEPARATION_OUTPUT_NOT_EMPTY` | An output buffer must be empty before calling `separate(...)`; a buffer that maps a file is refused too (the stems are in-memory buffers). |
| `SEPARATION_STEM_COUNT_MISMATCH` | `audioOuts.length !== getNumStems()`. |
| `ORCHESTRATION_CANCELLED` | `signal` aborted; `name` is `'AbortError'`. |
| `SEPARATION_OUT_OF_MEMORY` | Not enough memory for offline separation. Prefer `segmentation.mode: 'auto'` for long inputs. See [segmentation-engine.md](./segmentation-engine.md) · [memory-and-models.md](./memory-and-models.md). |
| `SEPARATION_INVALID_ARGUMENT` | TypeScript-side validation (e.g. wrong stem count, unsupported offline segmentation mode); native: a blank `instanceId`, or an init option that is not usable (wrong type, not whole, not finite, unknown `modelType` or `initMode`, required custom paths missing). |
| `SEPARATION_INSTANCE_NOT_FOUND` | No usable engine for the `instanceId`: never initialized, destroyed natively, or its re-init failed. A method of an engine object after its own `destroy()` throws `SEPARATION_DESTROYED` in JS instead (no native call). |
| `SEPARATION_INSTANCE_BUSY` | An init of the same instance id already runs, or a running use of its engine (a separation) (or the release of a destroyed instance's engine) did not end within 10 s, for an init of any kind, a first one too; the engine is unchanged and still usable, try again later. A destroy is never busy. |
| `SEPARATION_DESTROYED` | A method was called after `destroy()`. |
| `SEPARATION_DESTROY_FAILED` | The native release failed unexpectedly. On both platforms, a destroy that runs out of memory rejects with `SEPARATION_OUT_OF_MEMORY`. |

Live-overload start codes (`SEPARATION_BUFFER_NOT_FOUND`, `SEPARATION_BUFFER_KIND_MISMATCH`, `SEPARATION_BUFFER_NOT_RECORDING`, `SEPARATION_SAMPLE_RATE_MISMATCH`, `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED`): [separation-live.md](separation-live.md#error-codes).

---

## Use case examples

<details>
<summary>Separate a mix into stems and play vocals</summary>

Run offline separation into N stem buffers, then play stem 0 (vocals) for a quick A/B against the mix.

```ts
import { createSeparation } from 'react-native-sherpa-onnx/separation';
import {
  createOfflineAudioBufferFromFile,
  createEmptyOfflineAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm';

const sep = await createSeparation({ modelSource: { kind: 'fs', path: '/path/to/uvr' } });
const sr = await sep.getSampleRate();
const numStems = await sep.getNumStems();
const mixed = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/mix.wav' });
const stems = await Promise.all(
  Array.from({ length: numStems }, () => createEmptyOfflineAudioBuffer(sr)),
);

await sep.separate(mixed, stems);
const player = await createPcmPlayer(stems[0]!);
await player.play();

await sep.destroy();
await releasePipelineAudioBuffer(mixed);
for (const s of stems) await releasePipelineAudioBuffer(s);
```

</details>

<details>
<summary>Segmented separation for long mixes</summary>

Use auto `continuous_frames` checkpoints so long files separate in bounded chunks and keep peak RAM under control.

```ts
await sep.separate(mixed, stems, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'continuous_frames', checkpointIntervalMs: 2000 },
  },
  onProgress: (p) => console.log(p.currentSegment, p.totalSegments),
});
```

</details>

<details>
<summary>Export one stem to WAV</summary>

After separation, save a single stem (e.g. accompaniment) without re-running the model.

```ts
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

await sep.separate(mixed, stems);
await saveAudioAsFile(stems[1]!, { kind: 'fs', path: '/output/accompaniment.wav' }, 'wav');
```

</details>

## Example app


| ![Offline separation: batch mode with an initialized UVR model, two stems](./images/example/separation_offline_1.png) | ![Offline separation: loaded buffer, input ready and separation progress with Stop](./images/example/separation_offline_2.png) | ![Offline separation: separated vocals and accompaniment stems with Play and Save](./images/example/separation_offline_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Source separation screen in offline batch mode — left: Offline batch selected with the model choices and the initialized two-stem model; middle: the loaded audio buffer with the separation progress and the Stop button; right: the separated vocals and accompaniment stems, each with Play and a Save to option.*


The monorepo example exposes **Source separation (offline)** (`example/src/screens/separation/SeparationScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#source-separation-offline).

---

## See also

- [Source separation (live overload)](separation-live.md)
- [Speech enhancement (offline)](enhancement-offline.md)
- [STT offline (buffer patterns)](stt-offline.md)
- [Pipeline audio buffers — offline](audiobuffer-offline.md)
- [Execution providers](execution-providers.md)
- [Model setup](model-setup.md)
- [Memory and models](memory-and-models.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
