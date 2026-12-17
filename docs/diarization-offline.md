# Speaker diarization (offline)

**Status:** Android ✅ · iOS ✅ · Example app ✅

## Introduction

On-device **batch** speaker diarization: who spoke when in a recording, as anonymous cluster indices. Uses a **pyannote / reverb** segmentation model plus a separate **speaker-embedding** model and agglomerative clustering. Segmentation packs from the `speaker-segmentation-models` release contain **only** the pyannote/reverb ONNX — you must supply a speaker-embedding model separately (same packs as [speaker identification](speaker-identification-offline.md)).

**Sortformer / Nemotron-3 are not this API.** Those packs use [`createStreamingDiarization`](diarization-streaming.md) (same engine for live mic and file `feed`), optionally with `latencyPreset: 'offline'` for a large buffer. Do not pass them to `createDiarization`.

Import path: **`react-native-sherpa-onnx/diarization`**.

## Quick start

```ts
import {
  createDiarization,
  detectDiarizationModel,
} from 'react-native-sherpa-onnx/diarization';
import {
  createEmptyOfflineSegmentBuffer,
  getOfflineSegmentBufferSegments,
} from 'react-native-sherpa-onnx/segmentbuffer';

const detect = await detectDiarizationModel({
  kind: 'fs',
  path: '/path/to/sherpa-onnx-pyannote-segmentation-3-0',
});

const diar = await createDiarization({
  segmentation: {
    modelSource: { kind: 'fs', path: detect.paths!.model! },
  },
  embedding: {
    modelSource: {
      kind: 'fs',
      path: '/path/to/3dspeaker_speech_eres2net_base_sv_zh-cn_3dspeaker_16k.onnx',
    },
  },
  clustering: { threshold: 0.5 },
});

const segmentOut = await createEmptyOfflineSegmentBuffer({
  sourceAudioBufferId: audioIn,
});

const result = await diar.diarize(audioIn, segmentOut, {
  onProgress: (p) => console.log(p.fraction),
});

const segments = await getOfflineSegmentBufferSegments(segmentOut, 0, 4096);
// segments[i].kind === 'diarization'
// segments[i].payload.speaker === cluster id

await diar.destroy();
```

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`OfflineAudioBuffer`](audiobuffer-offline.md) | Mono PCM |
| **Segments out** | [`OfflineSegmentBuffer`](segmentbuffer-offline.md) | Empty buffer; segments written with `kind: 'diarization'` |
| **Engine** | `DiarizationEngine` via `createDiarization` | `diarize`, `recluster`, `getClusterEmbeddings`, `destroy` |

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `pyannote` | `model.onnx` (or `model.int8.onnx`) | `model` |
| `reverb` | `model.onnx` (or `model.int8.onnx`) | `model` |
| `sortformer` | A streaming-engine model: see [diarization-streaming.md](diarization-streaming.md#models). Detection reports it; an offline pack is `pyannote` or `reverb`. | none |

Validate category: **`diarization`**. Offline also needs a separate speaker-embedding ONNX (`ModelCategory.SpeakerEmbedding`). Detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Diarization`).

## API reference

### `detectDiarizationModel(source, options?)`

Detects `pyannote` / `reverb` / `sortformer` packs (prefers `model.onnx` over `model.int8.onnx`). Use before `createDiarization` to confirm pack layout. Unified detection: [model-detect.md](model-detect.md).

```ts
function detectDiarizationModel(
  source: FileSource,
  options?: { modelType?: DiarizationModelType; assetName?: string; debug?: boolean }
): Promise<DiarizationDetectModelResult>;
```

```ts
const det = await detectDiarizationModel({
  kind: 'fs',
  path: '/path/to/sherpa-onnx-pyannote-segmentation-3-0',
});
if (!det.success) throw new Error(det.error ?? 'Detection failed');
```

### `createDiarization(options)`

Creates a `DiarizationEngine`. Requires separate segmentation ONNX and speaker-embedding ONNX. Optional clustering tuning.

```ts
function createDiarization(
  options: DiarizationInitializeOptions
): Promise<DiarizationEngine>;
```

```ts
const diar = await createDiarization({
  segmentation: {
    modelSource: { kind: 'fs', path: '/path/to/pyannote-seg-model' },
  },
  embedding: {
    modelSource: { kind: 'fs', path: '/path/to/speaker-embedding.onnx' },
  },
  clustering: { threshold: 0.5, computeConfidence: true },
});
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `windowShiftRatio` | (`segmentation`) hop as a fraction of the window, in [0, 1], default 0.1 (0 = default) |
| `numClusters` | (`clustering`) whole number, default -1 (below 1 clusters by `threshold`) |
| `threshold` | (`clustering`) cosine dissimilarity, default 0.5 |
| `computeConfidence` | (`clustering`) default false |
| `minDurationOnMs` | drop turns shorter than this, in ms, default 300 |
| `minDurationOffMs` | merge same-speaker gaps up to this, in ms, default 500 |
| `minActiveRatio` | (`clustering`) in [0, 1], default 0.2 (0 clusters every embedding) |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |

An option value that is not usable rejects with `DIARIZATION_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, a range option outside its range, or a value of the wrong type. The two model files are resolved by the TypeScript layer from `modelSource` (a directory is detected with its `quantization`, which is honoured on both platforms; a pack without that file falls back per file to the files it has) and handed to native init; a missing one rejects with `DIARIZATION_INVALID_ARGUMENT` too. A model that cannot be found or loaded rejects with `DIARIZATION_INIT_FAILED`, `DIARIZATION_PROVIDER_FAILED` or `DIARIZATION_OUT_OF_MEMORY`. The embedding model comes from the process-wide embedding model cache, not from a speaker embedding extractor instance: a diarization engine takes no extractor id.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `DIARIZATION_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `DIARIZATION_INSTANCE_BUSY`. Offline and streaming engines are separate registries.

An `AbortSignal` cancels only the `diarize` call that received it, even while queued and without `onProgress`. Other calls on the same instance continue unless they share the aborted signal. Cancellation is cooperative. Native code checks again when inference finishes, including for single-window audio.

**Re-init and destroy while `diarize` is running (cancel rule).** `diarize` supports cancellation through `signal`. The quiesce step of a re-init or destroy cancels every `diarize` run of the instance. Each run rejects with `DIARIZATION_CANCELLED` before processing, between windows or embeddings, or before publishing the result ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)). `recluster` and `getClusterEmbeddings` have no cancel hook and finish on their lease; the re-init then waits for them (at most 10 s) and answers `DIARIZATION_INSTANCE_BUSY` when it takes longer, and the cancelled `diarize` runs are not restored.

### `engine.diarize(audioIn, segmentOut, options?)`

Runs the full pipeline and writes `{start, end, speaker}` into `segmentOut` natively (`kind: 'diarization'`, payload `{ source: 'diarization', speaker }`). When `clustering.computeConfidence` is `true`, each segment also gets `confidence` in `[-1, 1]`. If confidence was not requested or could not be computed, the field is omitted.

`segmentOut` must be an **empty** offline segment buffer (`seg_off_*`).

```ts
diarize(
  audioIn: OfflineAudioBufferIdSource,
  segmentOut: OfflineSegmentBufferIdSource,
  options?: DiarizeOptions
): Promise<DiarizeResult>;
```

```ts
const result = await diar.diarize(audioIn, segmentOut, {
  onProgress: (p) => console.log(`${(p.fraction * 100).toFixed(0)}%`),
  signal: abortController.signal,
});
console.log(result.numSpeakers, result.segmentCount);
```

**Clustering.** Only speaker embeddings whose chunk has at least `clustering.minActiveRatio` (default 0.2, i.e. 20%) of the segmentation window as clean (single-speaker) speech are clustered; the others are assigned to the nearest cluster centroid, so short noisy chunks cannot take over a cluster. If every embedding qualifies, or no more than `max(2, numClusters)` do, all embeddings are clustered together. `recluster` applies the same rule to the cached embeddings, with the `minActiveRatio` given at create (recluster cannot change it). `minActiveRatio: 0` disables the filter and clusters every embedding; values outside [0, 1] are rejected with `DIARIZATION_INVALID_ARGUMENT`. The vectors from `getClusterEmbeddings()` are the mean of the L2-normalized embeddings that were clustered, normalized to unit length (like enrolled speaker embeddings). Embeddings that were only assigned to a cluster do not enter it.

```ts
const diar = await createDiarization({ segmentation, embedding, clustering: { minActiveRatio: 0.3 } });
```

**Progress.** `onProgress` gets `DiarizationProgress` events while native code runs: `phase` is `'segmentation'` (one step per analysis window), then `'embedding'` (one step per speaker embedding), then `'clustering'`. `currentSegment` / `totalSegments` count the steps of the current phase and `fraction` covers the whole run. Events come at most about once per percent, plus one at each phase end; a final event with `fraction: 1` and no `phase` follows when the call finishes.

**Out of memory.** When native code runs out of memory, the call rejects with `code: 'DIARIZATION_OUT_OF_MEMORY'`. Running the same call again needs the same memory. Before a retry, lower the cost of the run, for example with a larger `segmentation.windowShiftRatio` (fewer windows, fewer embeddings) or by diarizing shorter parts of the audio, or stop.

### `engine.recluster(options?)`

Re-runs clustering on the **cached** embeddings from the last `diarize` — no re-inference. `computeConfidence` overrides the session flag when provided; otherwise the previous setting is kept.

```ts
recluster(options?: DiarizationReclusterOptions): Promise<DiarizeResult>;
```

```ts
const result = await diar.recluster({ numClusters: 3 });
console.log(result.numSpeakers, result.segments);
```

### `engine.getClusterEmbeddings()`

Mean embedding per cluster after the last `diarize` / `recluster`. Use these centroids to match enrolled SID names (who-spoke-when with labels), either via **`mapDiarizationToNames`** or manually with `sid.search(embedding)`.

```ts
getClusterEmbeddings(): Promise<DiarizationClusterEmbedding[]>;
```

```ts
const embeddings = await diar.getClusterEmbeddings();
// embeddings[i].speaker, embeddings[i].embedding (Float32Array)
```

End-to-end example (3 enrolled speakers + meeting with an unknown guest): **[diarization-named-timeline.md](./diarization-named-timeline.md)**.

### `engine.destroy()`

Releases the native diarization instance. Methods throw after this call. A destroy never waits and is never busy: the id is gone at once (a native call on it rejects with `DIARIZATION_INSTANCE_NOT_FOUND`; a method of the destroyed engine object throws `DIARIZATION_DESTROYED` in JS), a `diarize` run in flight is cancelled (it rejects with `DIARIZATION_CANCELLED`; `recluster` and `getClusterEmbeddings` have no cancel hook and finish on their engine), and the engine is released when the last such use ends. Destroying an unknown id resolves.

```ts
destroy(): Promise<void>;
```

```ts
await diar.destroy();
```

### `mapDiarizationToNames(diar, sid, diarizationSegments, options?)`

Composes `getClusterEmbeddings` + `sid.search` + reading the buffer filled by `diarize` into `{ clusterToName, timeline }`. See [diarization-named-timeline.md](./diarization-named-timeline.md).

```ts
function mapDiarizationToNames(
  diar: DiarizationEngine,
  sid: DiarizationNameSearch,
  diarizationSegments: OfflineSegmentBufferIdSource,
  options?: MapDiarizationToNamesOptions
): Promise<MapDiarizationToNamesResult>;
```

```ts
const { clusterToName, timeline } = await mapDiarizationToNames(
  diar, sid, segmentOut, { threshold: 0.5, signal: abortController.signal }
);
timeline.forEach((s) => console.log(s.name ?? 'Unknown', s.startUs, s.endUs));
```

`options.signal` is checked before each name search and before each page of segments is read; on abort the call rejects with `name: 'AbortError'`, `code: 'ORCHESTRATION_CANCELLED'`.

## Diarization payload (`source: 'diarization'`)

`diarize` writes each speaker turn into `segmentOut` as `kind: 'diarization'` (not `speech`) with this payload. Downstream code (e.g. `mapDiarizationToNames`) filters on `payload.source === 'diarization'`.

```ts
{ source: 'diarization'; speaker: number }
```

`speaker` is the anonymous 0-based cluster id. Optional per-segment `confidence` (when `clustering.computeConfidence: true`) lives on the segment meta, not inside the payload. See [segmentbuffer-offline.md](segmentbuffer-offline.md).

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| File decode path | `OfflineAudioBuffer` (`off_*`) | Meeting / podcast clip via `createOfflineAudioBufferFromFile(...)`. |
| Sample ingestion path | `OfflineAudioBuffer` (`off_*`) | App-owned PCM via `createOfflineAudioBufferFromSamples(...)`. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Anonymous speaker turns | `OfflineSegmentBuffer` (`seg_off_*`) | `kind: 'diarization'`, `payload.source: 'diarization'`. |
| Named timeline | `mapDiarizationToNames(...)` + SID | Cluster ids → enrolled names; see [diarization-named-timeline.md](diarization-named-timeline.md). |
| Streaming diarization | Sortformer path | [diarization-streaming.md](diarization-streaming.md) (no live overload of offline pyannote). |

```mermaid
flowchart LR
  A[OfflineAudioBuffer] --> B["createDiarization().diarize"]
  B --> C[OfflineSegmentBuffer diarization]
  C --> D[mapDiarizationToNames or UI]
```

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `DiarizationProgress` (`OrchestrationProgress` + `phase?`) | per segmentation window, per speaker embedding and for clustering (about one event per percent), then once with `fraction: 1` | optional on `DiarizeOptions` |

```ts
const result = await diar.diarize(audioIn, segmentOut, {
  onProgress: (p) => console.log(`${(p.fraction * 100).toFixed(0)}%`),
});
```

## Types

### Core diarization types (`react-native-sherpa-onnx/diarization`)

| Type | Description |
| --- | --- |
| `DiarizationModelType` | `DiarizationConcreteModelType \| 'auto'` |
| `DiarizationConcreteModelType` | `'pyannote' \| 'reverb' \| 'sortformer'` |
| `DIARIZATION_MODEL_TYPES` | Readonly runtime list of every `DiarizationModelType` (`'auto'` last) |
| `DiarizationDetectModelResult` | Return of `detectDiarizationModel()` |
| `DiarizationInitializeOptions` | `{ segmentation, embedding, clustering?, minDurationOnMs?, minDurationOffMs?, numThreads?, provider?, debug? }` |
| `DiarizationEngine.providerAttempts` / `executionProvider` | The `provider` request is tried for both models. `providerAttempts` lists the attempts of both, segmentation first, each with `model: 'segmentation' \| 'embedding'`; a shared embedding model created earlier reports the attempts that created it. `executionProvider` is the segmentation model's provider when it is not `'cpu'`, else the embedding model's. |
| `DiarizationSegmentationOptions` | `{ modelSource: FileSource; quantization?; windowShiftRatio? }` |
| `DiarizationEmbeddingOptions` | `{ modelSource: FileSource; quantization? }` |
| `DiarizationClusteringOptions` | `{ numClusters?; threshold?; computeConfidence?; minActiveRatio? }` — when `numClusters > 0`, threshold is ignored; `computeConfidence` enables silhouette confidence per segment (default `false`); `minActiveRatio` in [0, 1] is the minimum clean-speech share of the segmentation window for an embedding to be clustered (default `0.2`, `0` = off) |
| `DiarizeOptions` | `{ onProgress?; signal?; includeOverlap? }` |
| `DiarizationProgress` | `OrchestrationProgress` + `phase?: 'segmentation' \| 'embedding' \| 'clustering'` |
| `DiarizeResult` | `{ status, numSpeakers, segmentCount, sampleRate, processingTimeMs, speakersPerFrame?, segments? }` |
| `DiarizationReclusterOptions` | `{ numClusters?; threshold?; computeConfidence? }` |
| `DiarizationClusterEmbedding` | `{ speaker: number; embedding: Float32Array }` |
| `DiarizationEngine` | `diarize`, `recluster`, `getClusterEmbeddings`, `destroy` |
| `DiarizationNameSearch` | Duck-typed SID gallery — `{ search(embedding, options?): Promise<string \| null> }` |
| `MapDiarizationToNamesOptions` | `{ threshold?: number }` — cosine similarity threshold, default `0.5` |
| `MapDiarizationToNamesResult` | `{ clusterToName: Map<number, string \| null>; timeline: NamedDiarizationSpan[] }` |
| `NamedDiarizationSpan` | `{ startSample, endSample, sampleRate, startUs, endUs, clusterId, name }` |
| `DiarizationErrorCode` | Error code object (`DESTROYED`, `INVALID_ARGUMENT`, `INIT_FAILED`, `INSTANCE_NOT_FOUND`, `INSTANCE_BUSY`, `CANCELLED`, `BUFFER_NOT_FOUND`, `BUFFER_KIND_MISMATCH`, `BUFFER_NOT_RECORDING`, `SAMPLE_RATE_MISMATCH`, `FAILED`, `PROVIDER_FAILED`, `OUT_OF_MEMORY`) |
| `OrchestrationProgress` | Shared offline progress payload (`currentSegment`, `totalSegments`, `fraction`, …) |

### Related buffer types

| Type | Description |
| --- | --- |
| `OfflineAudioBufferIdSource` | Offline audio ref passed to `diarize` |
| `OfflineSegmentBufferIdSource` | Offline segment buffer for `segmentOut` |

See [audiobuffer-offline.md](audiobuffer-offline.md) · [segmentbuffer-offline.md](segmentbuffer-offline.md).

### Additional exported types

- `DiarizationProgressPhase` — Stage reported by the offline diarization progress callback.

---

## Error codes

| Code | Typical reason |
| --- | --- |
| `DIARIZATION_INVALID_ARGUMENT` | A blank `instanceId`, an init option that is not usable (wrong type, not whole, not finite, out of range, a model path missing), missing/malformed args (e.g. wrong buffer kind) |
| `SEGMENT_INVALID_STATE` | `segmentOut` already holds segments; checked before the run, the same on both platforms. |
| `DIARIZATION_DESTROYED` | A method was called after `destroy()`. |
| `DIARIZATION_INIT_FAILED` | Engine init failed (missing model / ORT). `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `DIARIZATION_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `DIARIZATION_INSTANCE_NOT_FOUND` | No usable engine for the `instanceId`: never initialized, destroyed natively, or its re-init failed. A method of an engine object after its own `destroy()` throws `DIARIZATION_DESTROYED` in JS instead (no native call). |
| `DIARIZATION_INSTANCE_BUSY` | An init of the same instance id already runs, or a running use of its engine (a diarize run) did not end within the wait of a re-init; the engine is unchanged and still usable, try again later. A destroy is never busy. |
| `DIARIZATION_CANCELLED` | Operation cancelled. Through `signal` the call rejects with `name: 'AbortError'` (before or during the run), like the other offline engines; a `destroy()` or re-init of the instance during the run rejects with `DIARIZATION_CANCELLED` and `name: 'AbortError'` too (one shape for every cancel); a run that never started because the instance was destroyed first rejects `DIARIZATION_INSTANCE_NOT_FOUND`. |
| `DIARIZATION_BUFFER_NOT_FOUND` | Audio or segment buffer id missing/released |
| `DIARIZATION_BUFFER_KIND_MISMATCH` | The audio input is not an offline audio buffer (`off_*`), or the segment output is not an offline segment buffer (`seg_off_*`). |
| `DIARIZATION_BUFFER_EMPTY` | The audio input buffer holds no samples. |
| `DIARIZATION_OUT_OF_MEMORY` | Native code ran out of memory during `diarize`; a retry of the same call needs the same memory (see **Out of memory** above) |
| `DIARIZATION_DETECT_FAILED` | Model detection failed or pack layout invalid |
| `DIARIZATION_DESTROY_FAILED` | The native release failed for the offline or streaming engine. On both platforms, a destroy that runs out of memory rejects with `DIARIZATION_OUT_OF_MEMORY`. |
| `DIARIZATION_INTERNAL_ERROR` | An unexpected native failure. |
| `DIARIZATION_METADATA_READ_FAILED` | The model metadata could not be read. |
| `DIARIZATION_MODEL_LOAD_FAILED` | A model of the diarization pipeline did not load. |

## Architecture note

The native core is a **shared C++** pipeline (Android + iOS): pyannote ONNX via
ORT, powerset decode, timeline stitch, sherpa C-API embedding extractor (refcounted
registry), and own agglomerative clustering (optional silhouette confidence,
ported from upstream `compute_confidence`). It does **not** wrap the upstream
`SherpaOnnxOfflineSpeakerDiarization` monolith (`_Exit` risk). See
[internal/speaker-embedding-foundation.md](./internal/speaker-embedding/speaker-embedding-foundation.md) §10.

## Status

- Offline batch: Android / iOS
- Streaming diarization: not shipped — see [diarization-streaming.md](./diarization-streaming.md)
  (true streaming planned; **live overload intentionally not planned**)
- `speech_pyannote_segmentation` evaluator for the shared segmentation engine: **shipped** (offline union spans; see [segmentation-engine.md](./segmentation-engine.md))

## Use case examples

<details>
<summary>Diarize a recording into speaker cluster segments</summary>

Provide pyannote/reverb segmentation plus a speaker-embedding pack, then read `kind: 'diarization'` rows from the output segment buffer.

```ts
import { createDiarization } from 'react-native-sherpa-onnx/diarization';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyOfflineSegmentBuffer,
  getOfflineSegmentBufferSegments,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

const diar = await createDiarization({
  segmentation: { modelSource: { kind: 'fs', path: '/path/to/pyannote-seg' } },
  embedding: { modelSource: { kind: 'fs', path: '/path/to/speaker-embedding.onnx' } },
  clustering: { threshold: 0.5 },
});
const audioIn = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/meeting.wav' });
const segmentOut = await createEmptyOfflineSegmentBuffer({ sourceAudioBufferId: audioIn });

await diar.diarize(audioIn, segmentOut, { onProgress: (p) => console.log(p.fraction) });
const segments = await getOfflineSegmentBufferSegments(segmentOut, 0, 4096);
for (const s of segments) {
  if (s.kind === 'diarization') console.log(s.payload?.speaker, s.startSample, s.endSample);
}

await releasePipelineSegmentBuffer(segmentOut);
await releasePipelineAudioBuffer(audioIn);
await diar.destroy();
```

</details>

<details>
<summary>Tune clustering at init time</summary>

Raise/lower the clustering threshold (and optionally compute confidence) when initializing the engine for noisier or cleaner meetings.

```ts
const diar = await createDiarization({
  segmentation: { modelSource: { kind: 'fs', path: '/path/to/pyannote-seg' } },
  embedding: { modelSource: { kind: 'fs', path: '/path/to/speaker-embedding.onnx' } },
  clustering: { threshold: 0.6, computeConfidence: true },
});
```

</details>

<details>
<summary>Export a who-spoke-when timeline for UI/clipboard</summary>

After `diarize`, map segment rows into a simple timeline list the app can render or copy.

```ts
const segments = await getOfflineSegmentBufferSegments(segmentOut, 0, 4096);
const timeline = segments
  .filter((s) => s.kind === 'diarization')
  .map((s) => ({
    speaker: s.payload?.speaker,
    startSample: s.startSample,
    endSample: s.endSample,
    confidence: s.payload?.confidence,
  }));
console.log(JSON.stringify(timeline, null, 2));
```

</details>

## Example app


| ![Offline diarization: segmentation and embedding model choices with tuning values](./images/example/diarization_offline_1.png) | ![Offline diarization: Run Diarization button and speaker airtime analytics](./images/example/diarization_offline_2.png) | ![Offline diarization: turn timeline and diagnostics log](./images/example/diarization_offline_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Speaker diarization (offline) screen — left: the segmentation and embedding model choices with the diarization tuning controls; middle: the Run Diarization and Recluster buttons with the speaker airtime cards and totals; right: the speaker turn timeline and the diagnostics log.*


The monorepo example exposes **Speaker diarization (offline)** as a developer showcase for this API. See [example/README.md](../example/README.md#speaker-diarization-offline).

---

## See also

- [diarization-named-timeline.md](./diarization-named-timeline.md) — SID enroll + diarize → named who-spoke-when
- [diarization-streaming.md](./diarization-streaming.md) — streaming plans; why no live overload
- [speaker-identification-offline.md](./speaker-identification-offline.md) — named-speaker gallery
- [segmentation-engine.md](./segmentation-engine.md) — `speech_pyannote_segmentation` (union speech spans only)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread,
inspect the SDK **last-activity ring buffer**. Full details:
[native-diagnostics.md](./native-diagnostics.md).
