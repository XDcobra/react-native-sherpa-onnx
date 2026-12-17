# Speaker Identification (offline)

## Introduction

On-device **named-speaker** enrollment and identification on a shared speaker-embedding foundation. Enroll known voices, then identify or verify speakers against the gallery — answers **who** spoke, not anonymous clusters ([Speaker Diarization](diarization-offline.md)). Use whole-buffer APIs for short clips or segment-buffer APIs for labeled speech timelines; continuous mic use is the [live overload](speaker-identification-live.md).

Import path: **`react-native-sherpa-onnx/speaker-identification`**.

## Quick start

```ts
import {
  createSpeakerIdentification,
  detectSpeakerEmbeddingModel,
} from 'react-native-sherpa-onnx/speaker-identification';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

const modelDir = {
  kind: 'fs' as const,
  path: '/absolute/path/to/speaker-embedding-model-dir',
};

const det = await detectSpeakerEmbeddingModel(modelDir, { modelType: 'auto' });
if (!det.success) {
  throw new Error(det.error ?? 'Speaker embedding detection failed');
}

const sid = await createSpeakerIdentification({
  modelSource: modelDir,
  modelType: (det.modelType as 'wespeaker' | '3d-speaker' | 'nemo' | 'auto') ?? 'auto',
  numThreads: 2,
  provider: 'cpu',
});

try {
  const aliceClip = await createOfflineAudioBufferFromFile({
    kind: 'fs',
    path: '/absolute/path/alice.wav',
  });
  const query = await createOfflineAudioBufferFromFile({
    kind: 'fs',
    path: '/absolute/path/query.wav',
  });

  await sid.enroll('alice', aliceClip);
  const { name } = await sid.identify(query, { threshold: 0.5 });
  console.log(name); // 'alice' | null

  await releasePipelineAudioBuffer(aliceClip);
  await releasePipelineAudioBuffer(query);
} finally {
  await sid.destroy();
}
```

### Segment-buffer enroll + label

Symmetric to whole-buffer APIs: PCM audio **plus** speech ranges.

```ts
import {
  createEmptyOfflineSegmentBuffer,
  getOfflineSegmentBufferSegments,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

await sid.enrollOfflineSegments('alice', interviewAudio, aliceSpeechSegs);

const labeledOut = await createEmptyOfflineSegmentBuffer({
  sourceAudioBufferId: interviewAudio,
});

try {
  const { labeledCount, unknownCount } = await sid.labelOfflineSegments(
    interviewAudio, vadSegs, labeledOut, { threshold: 0.5 },
  );
  console.log({ labeledCount, unknownCount });

  const rows = await getOfflineSegmentBufferSegments(labeledOut);
  for (const row of rows) {
    if (row.kind === 'speech' && row.payload?.source === 'sid') {
      console.log(row.startSample, row.endSample, row.payload.speakerName);
    }
  }
} finally {
  await releasePipelineSegmentBuffer(labeledOut);
}
```

`labelOfflineSegments` does **not** mutate `vadSegs`. It stages a live segment buffer, then populates the empty `labeledOut` offline snapshot (same writeback pattern as offline VAD merge).

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`OfflineAudioBuffer`](audiobuffer-offline.md) | Populated PCM (full clip or ranges via segment spans) |
| **Segments in / out** | [`OfflineSegmentBuffer`](segmentbuffer-offline.md) | Required for `*OfflineSegments` APIs; Out gets `payload.source: 'sid'` |
| **Return** | per API | `identify` → `{ name }`; `verify` → `boolean`; `labelOfflineSegments` → counts; see API reference |
| **Engine** | `SpeakerIdentificationEngine` via `createSpeakerIdentification` | `enroll` / `identify` / `verify` / `label*` / manager helpers |

Segment APIs always need the **PCM** buffer. Empty speech ranges and non-`speech` rows are skipped. `enrollOfflineSegments` / `verifyOfflineSegments` reject when no usable speech span remains.

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `wespeaker` | `*.onnx` (WeSpeaker embedding) | `model` |
| `3d-speaker` | `*.onnx` (3D-Speaker embedding) | `model` |
| `nemo` | `*.onnx` (NeMo speaker embedding) | `model` |

Validate category: **`speakerEmbedding`**. Overview: [README — Speaker Identification](../README.md#supported-model-types) · detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.SpeakerEmbedding`).

## API reference

### `detectSpeakerEmbeddingModel(source, options?)`

File-based detection **without** initializing the engine. Available from **`react-native-sherpa-onnx/speaker-identification`** (DX re-export) and **`react-native-sherpa-onnx/speaker-embedding`** (shared foundation). Unified detection: [model-detect.md](model-detect.md).

```ts
function detectSpeakerEmbeddingModel(
  source: FileSource,
  options?: {
    modelType?: SpeakerEmbeddingModelType;
    assetName?: string;
  }
): Promise<SpeakerEmbeddingDetectModelResult>;
```

```ts
const det = await detectSpeakerEmbeddingModel(modelDir, { modelType: 'auto' });
if (!det.success) throw new Error(det.error ?? 'detection failed');
```

### `createSpeakerIdentification(options)`

Creates a `SpeakerIdentificationEngine`. Init modes: **`auto`** (default — `modelSource` + optional `modelType` / `quantization`) or **`custom`** (`customConfig: { model }`). The extractor is **ref-counted** so diarization can share the same weights; each SID instance owns its own **named-speaker manager**.

```ts
function createSpeakerIdentification(
  options: SpeakerEmbeddingInitializeOptions
): Promise<SpeakerIdentificationEngine>;
```

```ts
const sid = await createSpeakerIdentification({
  modelSource: modelDir,
  modelType: 'wespeaker',
  numThreads: 2,
});
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |

An option value that is not usable rejects with `SPEAKER_EMBEDDING_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, or a value of the wrong type. So does a `modelType` other than `wespeaker`, `3d-speaker` or `nemo` (or `'auto'`), a custom init without `modelType` or `customConfig` (or with required paths missing in it), and an `initMode` other than `'auto'` / `'custom'`. With `initMode: 'auto'`, `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `SPEAKER_EMBEDDING_INIT_FAILED`, `SPEAKER_EMBEDDING_PROVIDER_FAILED` or `SPEAKER_EMBEDDING_OUT_OF_MEMORY`.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `SPEAKER_EMBEDDING_INSTANCE_BUSY`. A manager create follows the same rules for the manager id (it can answer `SPEAKER_EMBEDDING_INSTANCE_BUSY` too). A call that uses a manager holds it only around the one manager operation (search, add, verify, label), never during the embedding compute, so a manager create or destroy does not wait for a running extraction. An extractor and a manager of speaker identification load side by side (separate registries).

**Re-init and destroy while an embedding is computing (cancel rule).** An extractor call that carries an `operationId` (`computeEmbedding`, `identify` on audio buffers) has a cancel hook, so a re-init or a destroy of the extractor cancels it ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): it rejects with `SPEAKER_EMBEDDING_CANCELLED` at its next checkpoint (the model run itself is not interruptible). A call without an `operationId` finishes on its lease (the re-init waits for it up to 10 s, then rejects with `SPEAKER_EMBEDDING_INSTANCE_BUSY`). The live pipeline of the extractor ends as `stopped`. A manager has no cancellable run.

Concurrent loads of the same embedding model path, provider, thread count and debug setting share one creation attempt, including its provider report. A later call can retry a failed load. Different configurations can load in parallel.

The extractor and the named-speaker manager of an engine live in one shared native registry per kind (the same on Android and iOS): every use (an embedding, `identify` / `verify` / `enroll`, a manager call, a live pipeline run) holds the engine while it runs. A manager id without a usable manager (never created or destroyed) rejects its calls with `SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND`; a manager dimension that is not a whole number of at least 1 rejects with `SPEAKER_EMBEDDING_INVALID_ARGUMENT`, a manager that cannot be created with `SPEAKER_EMBEDDING_MANAGER_FAILED`.

### `sid.enroll(name, audio)`

Enroll a named speaker from one or more offline audio buffers. Multiple clips are averaged (L2-normalized) by the native manager. Fails if the name already exists.

```ts
enroll(
  name: string,
  audio: OfflineAudioBufferIdSource | OfflineAudioBufferIdSource[]
): Promise<void>;
```

```ts
await sid.enroll('alice', aliceClip);
await sid.enroll('bob', [bobClipA, bobClipB]);
```

### `sid.enrollOfflineSegments(nameOrNames, audioIn, segmentsIn, options?)`

Enroll from speech spans in an offline segment buffer. A single `string` averages all spans under one name. A `string[]` maps one name per speech span (length must match the speech-span count); duplicate names are grouped and averaged.

```ts
enrollOfflineSegments(
  nameOrNames: string | string[],
  audioIn: OfflineAudioBufferIdSource,
  segmentsIn: OfflineSegmentBufferIdSource,
  options?: SpeakerIdentificationSegmentOptions
): Promise<void>;
```

```ts
await sid.enrollOfflineSegments('alice', interviewAudio, aliceSegs);
await sid.enrollOfflineSegments(['alice', 'bob', 'alice'], audio, vadSegs);
```

### `sid.identify(audio, options?)`

Extract an embedding from the audio buffer, search the enrolled gallery, and return the best match. `name` is `null` when below threshold / unknown. Default `threshold` is `0.5`.

```ts
identify(
  audio: OfflineAudioBufferIdSource,
  options?: { threshold?: number }
): Promise<{ name: string | null }>;
```

```ts
const { name } = await sid.identify(query, { threshold: 0.5 });
console.log(name); // 'alice' | null
```

### `sid.search(embedding, options?)`

Gallery search with a precomputed `Float32Array` (e.g. a diarization cluster centroid from `getClusterEmbeddings()`). Returns the best enrolled name above threshold, or `null`.

```ts
search(
  embedding: Float32Array,
  options?: { threshold?: number }
): Promise<string | null>;
```

```ts
const name = await sid.search(centroidVector, { threshold: 0.5 });
```

### `sid.labelOfflineSegments(audioIn, segmentsIn, segmentsOut, options?)`

Identify each speech span and write a labeled copy into an empty `segmentsOut` buffer (`payload.source: 'sid'`). Optional `onProgress` / `onLabeled` callbacks.

```ts
labelOfflineSegments(
  audioIn: OfflineAudioBufferIdSource,
  segmentsIn: OfflineSegmentBufferIdSource,
  segmentsOut: OfflineSegmentBufferIdSource,
  options?: SpeakerIdentificationLabelOptions
): Promise<{ labeledCount: number; unknownCount: number }>;
```

```ts
const { labeledCount, unknownCount } = await sid.labelOfflineSegments(
  audio, vadSegs, labeledOut, {
    threshold: 0.5,
    onLabeled: (e) => console.log(e.segmentIndex, e.speakerName),
  },
);
```

### `sid.verify(name, audio, options?)`

Cosine check of one offline audio buffer against one enrolled name. Default `threshold` is `0.5`.

```ts
verify(
  name: string,
  audio: OfflineAudioBufferIdSource,
  options?: { threshold?: number }
): Promise<boolean>;
```

```ts
const ok = await sid.verify('alice', queryClip, { threshold: 0.5 });
```

### `sid.verifyOfflineSegments(nameOrNames, audioIn, segmentsIn, options?)`

Per speech span: native verify against an enrolled name. A single `string` checks the same name on every span. A `string[]` maps one expected name per span. Optional `onProgress` / `onVerified`.

```ts
verifyOfflineSegments(
  nameOrNames: string | string[],
  audioIn: OfflineAudioBufferIdSource,
  segmentsIn: OfflineSegmentBufferIdSource,
  options?: SpeakerIdentificationVerifyOptions
): Promise<{ matchCount: number; mismatchCount: number; matches: boolean[] }>;
```

```ts
const { matchCount, mismatchCount, matches } = await sid.verifyOfflineSegments(
  ['alice', 'bob', 'alice'], audio, vadSegs, {
    onVerified: (e) => console.log(e.segmentIndex, e.expectedName, e.matched),
  },
);
```

### Cancel (segment-buffer calls)

`enrollOfflineSegments`, `labelOfflineSegments` and `verifyOfflineSegments` take an `AbortSignal` as `signal`. It is checked before the call starts and before each native step: each span for label and verify, each speaker for enroll. A step that is already running in native code finishes first. On abort the promise rejects with an error whose `name` is `'AbortError'` and `code` is `'ORCHESTRATION_CANCELLED'` (check with `isOrchestrationCancelledError`). No callback follows the rejection. If the signal aborts while the last step runs, the call still resolves.

| Call | State after abort |
| --- | --- |
| `enrollOfflineSegments` | Speakers this call already enrolled are removed again; the gallery is as before the call. |
| `labelOfflineSegments` | The staging buffer is released; `segmentsOut` stays empty. |
| `verifyOfflineSegments` | Nothing to release; no result. |

Without callbacks, `labelOfflineSegments` labels all spans in one native pass. A call with a `signal` runs span by span instead, so it can stop between spans.

```ts
const controller = new AbortController();
const run = sid.labelOfflineSegments(audio, vadSegs, labeledOut, {
  signal: controller.signal,
});
// elsewhere: controller.abort();
```

### Cancel (one embedding)

`sid.identify(audio, { signal })` and the standalone `createSpeakerEmbeddingEngine(...).extractFromOfflineAudio(audio, range, { signal })` stop inside one embedding. On abort the call rejects with `name: 'AbortError'` and `code: 'SPEAKER_EMBEDDING_CANCELLED'` (`SpeakerEmbeddingErrorCode.CANCELLED`). A signal that is already aborted rejects at once; no result follows the rejection.

A cancel takes effect while the call waits for the model (which diarization and other calls on the same model share), while the audio is prepared, and right after the model run. The model run itself cannot be interrupted: a cancel during it rejects when the run ends, and its embedding is dropped. A longer span runs longer, so cut long audio into spans (`labelOfflineSegments`, or `extractFromOfflineAudio` with a `range`) to keep the wait after a cancel short.

```ts
const controller = new AbortController();
const who = sid.identify(audio, { signal: controller.signal });
// elsewhere: controller.abort();
await who.catch((e) => e.name === 'AbortError'); // true
```

Diarization stops between embeddings with `signal` (see [diarization-offline.md](diarization-offline.md)); the per-span calls above stop between spans; `identify` and `extractFromOfflineAudio` also stop inside one embedding.

### `sid.removeSpeaker(name)` / `sid.listSpeakers()` / `sid.contains(name)` / `sid.numSpeakers()`

Named-speaker manager helpers.

```ts
removeSpeaker(name: string): Promise<boolean>;
listSpeakers(): Promise<string[]>;
contains(name: string): Promise<boolean>;
numSpeakers(): Promise<number>;
```

```ts
await sid.removeSpeaker('alice');
const names = await sid.listSpeakers();
const has = await sid.contains('bob');
const count = await sid.numSpeakers();
```

### `sid.exportEnrollments()` / `sid.importEnrollments(bundle, options?)`

Cross-session enrollment snapshot. The SDK does **not** write files — apps store/load the `SpeakerEnrollmentBundle` JSON themselves.

```ts
exportEnrollments(): Promise<SpeakerEnrollmentBundle>;
importEnrollments(
  bundle: SpeakerEnrollmentBundle,
  options?: { replaceExisting?: boolean }
): Promise<{ imported: number; skipped: number }>;
```

```ts
const bundle = await sid.exportEnrollments();
await saveJson('sid-enrollments.json', bundle);

const restored = await loadJson('sid-enrollments.json');
await sid.importEnrollments(restored, { replaceExisting: true });
```

### `sid.destroy()`

Releases the named-speaker manager and drops the extractor ref-count. Do not call any method after this. A destroy never waits and is never busy: the id is gone at once (a native call on it rejects with `SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND`; a method of the destroyed SID object throws `SPEAKER_IDENTIFICATION_DESTROYED` in JS), the live pipeline of the engine ends as `stopped`, an embedding that carries an `operationId` is cancelled (`SPEAKER_EMBEDDING_CANCELLED`), one without finishes on its engine, and the engine is released when the last such run ends. Destroying an unknown id resolves.

```ts
destroy(): Promise<void>;
```

```ts
await sid.destroy();
```

## Speech payload (`source: 'sid'`)

`labelOfflineSegments` / live labeling write each identified utterance into `segmentsOut` as `kind: 'speech'` with this payload. Downstream code can filter on `payload.source === 'sid'`; `speakerName` is `null` when search is below threshold / unknown.

```ts
{ source: 'sid'; speakerName: string | null }
```

Allowed keys: `source`, `speakerName` only. See [segmentbuffer-offline.md](segmentbuffer-offline.md).

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| File decode path | `OfflineAudioBuffer` (`off_*`) | Enrollment / identify clips via `createOfflineAudioBufferFromFile(...)`. |
| Sample ingestion path | `OfflineAudioBuffer` (`off_*`) | App-owned PCM via `createOfflineAudioBufferFromSamples(...)`. |
| Offline / streaming VAD | `OfflineSegmentBuffer` (`seg_off_*`) | Speech ranges for `enrollOfflineSegments` / `labelOfflineSegments` (PCM still required). |
| App-filtered spans | `OfflineSegmentBuffer` (`seg_off_*`) | e.g. even interview turns rebuilt into a new offline segment snapshot. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Identify result | `{ name: string \| null }` | Whole-buffer `identify` — no segment Out. |
| Labeled timeline | `OfflineSegmentBuffer` (`seg_off_*`) | Empty `segmentsOut` filled with `payload.source: 'sid'`. |
| UI / export | Segment metadata | Read via `getOfflineSegmentBufferSegments(...)`. |
| Diarization | Shared embedding Runner | Same weights via C++ registry; anonymous clusters are **not** SID — see [diarization-offline.md](diarization-offline.md). |

```mermaid
flowchart LR
  A[OfflineAudioBuffer] --> C[createSpeakerIdentification]
  B[OfflineSegmentBuffer speech] --> C
  C --> D[enroll / enrollOfflineSegments]
  C --> E[identify]
  C --> F[labelOfflineSegments]
  F --> G[OfflineSegmentBuffer source sid]
```

More end-to-end patterns: [feature-pipelines.md#speaker-identification-offline-patterns](feature-pipelines.md#speaker-identification-offline-patterns).


## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `OrchestrationProgress` | start of each offline segment step | `enrollOfflineSegments` / `labelOfflineSegments` / `verifyOfflineSegments` only; whole-buffer APIs: none |
| `onLabeled` | `SpeakerIdentificationLabeledSegmentEvent` | after each span is identified and appended | feature callback — already includes `speakerName` / ranges (no buffer pull); `labelOfflineSegments` only |
| `onVerified` | `SpeakerIdentificationVerifiedSegmentEvent` | after each span is verified | feature callback — already includes match fields (no buffer pull); `verifyOfflineSegments` only |

Shapes: [Types](#types).

```ts
await sid.labelOfflineSegments(audio, vadSegs, labeledOut, {
  threshold: 0.5,
  onProgress: (p) => console.log(p.currentSegment, p.totalSegments),
  // feature callback — already includes speakerName (no pull):
  onLabeled: (e) => console.log(e.segmentIndex, e.speakerName),
});
```

Live overload uses `onLabeled` only (no offline `onProgress`) — see [speaker-identification-live.md](speaker-identification-live.md#js-events).

### `assertSpeakerEmbeddingCustomConfig(customConfig)`

```ts
function assertSpeakerEmbeddingCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertSpeakerEmbeddingCustomConfig } from 'react-native-sherpa-onnx/speaker-identification';
assertSpeakerEmbeddingCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `SPEAKER_EMBEDDING_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. The same validator is available from `react-native-sherpa-onnx/speaker-embedding` for speaker-embedding configurations. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

## Types

### Core SID types (`react-native-sherpa-onnx/speaker-identification`)

| Type | Description |
| --- | --- |
| `SpeakerEmbeddingModelType` | `SpeakerEmbeddingConcreteModelType \| 'auto'` |
| `SpeakerEmbeddingConcreteModelType` | `'wespeaker' \| '3d-speaker' \| 'nemo'` |
| `SPEAKER_EMBEDDING_MODEL_TYPES` | Readonly runtime list of every `SpeakerEmbeddingModelType` (`'auto'` last) |
| `SpeakerEmbeddingDetectModelResult` | Return of `detectSpeakerEmbeddingModel()` |
| `SpeakerEmbeddingInitializeOptions` | Speaker-embedding init options (`initMode`, `modelSource` / `customConfig`, `numThreads`, `provider`, `debug`) |
| `SpeakerIdentificationEngine` | `enroll`, `enrollOfflineSegments`, `identify`, `search`, `labelOfflineSegments`, `labelLiveSegments`, `verify`, `verifyOfflineSegments`, manager helpers, `exportEnrollments`, `importEnrollments`, `destroy` |
| `SpeakerIdentificationIdentifyResult` | `{ name: string \| null }` |
| `SpeakerIdentificationLabelResult` | `{ labeledCount: number; unknownCount: number }` |
| `SpeakerIdentificationVerifyResult` | `{ matchCount: number; mismatchCount: number; matches: boolean[] }` |
| `SpeakerIdentificationThresholdOptions` | `{ threshold?: number }` (default `0.5`) |
| `SpeakerIdentificationSegmentOptions` | Threshold + optional `onProgress`, `signal` |
| `SpeakerIdentificationLabelOptions` | Segment options + optional `onLabeled` |
| `SpeakerIdentificationVerifyOptions` | Segment options + optional `onVerified` |
| `SpeakerIdentificationLabeledSegmentEvent` | Per-span offline label result (`segmentIndex`, `totalSegments`, ranges, `speakerName`) |
| `SpeakerIdentificationVerifiedSegmentEvent` | Per-span offline verify result (`segmentIndex`, `totalSegments`, ranges, `expectedName`, `matched`) |
| `SpeakerEnrollmentBundle` | `{ version: 1, dim, modelKey?, speakers }` — cross-session snapshot |
| `SpeakerEnrollmentEntry` | `{ name: string; embeddings: number[][] }` |
| `ImportEnrollmentsOptions` | `{ replaceExisting?: boolean }` |
| `ImportEnrollmentsResult` | `{ imported: number; skipped: number }` |
| `OrchestrationProgress` | Shared offline progress payload (`currentSegment`, `totalSegments`, `fraction`, …) |
| `OrchestrationErrorCode`, `isOrchestrationCancelledError` | Cancel error code (`ORCHESTRATION_CANCELLED`) and a guard for it |
| `SpeakerEmbeddingErrorCode` | Error code object from the native speaker-embedding layer |

Live-only types (`SpeakerIdentificationLiveLabelOptions`, `SpeakerIdentificationLiveLabeledSegmentEvent`, `SpeakerIdentificationPipelineHandle`): [speaker-identification-live.md](speaker-identification-live.md#types).

### Related buffer types

| Type | Description |
| --- | --- |
| `OfflineAudioBufferIdSource` | Offline audio ref or handle passed to enroll / identify / label / verify |
| `OfflineSegmentBufferIdSource` | Offline segment ref or handle for speech spans / label output |

See [audiobuffer-offline.md](audiobuffer-offline.md) · [segmentbuffer-offline.md](segmentbuffer-offline.md).

### Additional exported types

- `SpeakerIdentificationIdentifyOptions` — Options for an offline speaker identification operation.
- `SpeakerEmbeddingCustomConfig`, `SpeakerEmbeddingCustomPathKey` — Explicit embedding-model file layout and the available file field names. Both types are also exported from `react-native-sherpa-onnx/speaker-embedding`.
- `OrchestrationCancelledError` — The `AbortError` recognized by `isOrchestrationCancelledError` with code `ORCHESTRATION_CANCELLED`.

## Error codes

| Error code | Explanation |
| --- | --- |
| `SPEAKER_EMBEDDING_DETECT_FAILED` | `detectSpeakerEmbeddingModel` failed or returned no usable layout. |
| `SPEAKER_EMBEDDING_INIT_FAILED` | Extractor init failed (invalid model path/type or native construct failure). `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `SPEAKER_EMBEDDING_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `SPEAKER_EMBEDDING_OUT_OF_MEMORY` | A native allocation failed (`std::bad_alloc`) while loading the extractor or computing an embedding. The message keeps the native text. |
| `SPEAKER_EMBEDDING_COMPUTE_FAILED` | Embedding extraction failed for an offline audio buffer / range. |
| `SPEAKER_EMBEDDING_MANAGER_FAILED` | Named-speaker manager create / add / search / verify / getEmbedding failed. |
| `SPEAKER_EMBEDDING_BUFFER_NOT_FOUND` | Audio buffer id missing from the audio registry (released or never created), also when it is released while the run reads it (both platforms). |
| `AUDIO_BUFFER_SOURCE_MODIFIED` | The file an offline buffer maps was changed in place before the run read it (both platforms). |
| `SPEAKER_EMBEDDING_BUFFER_KIND_MISMATCH` | A non-offline audio buffer was passed to offline extract. |
| `SPEAKER_EMBEDDING_BUFFER_EMPTY` | Offline audio buffer (or extracted range) has no samples. |
| `SPEAKER_IDENTIFICATION_DESTROYED` | A method of the SID object was called after its own `destroy()` (thrown in JS, no native call). |
| `SPEAKER_EMBEDDING_DESTROYED` | The extractor or manager object under a SID object was used after its own destroy (a method of the SID object itself throws `SPEAKER_IDENTIFICATION_DESTROYED`). |
| `SPEAKER_IDENTIFICATION_INVALID_ARGUMENT` | Invalid names, spans or options, or `onProgress` / `onLabeled` / `onVerified` provided but not a function. |
| `ORCHESTRATION_CANCELLED` | `signal` aborted; `name` is `'AbortError'`. |
| `SPEAKER_IDENTIFICATION_ENROLL_INVALID_RESULT` | Export listed a speaker but native `GetEmbedding` returned no usable vector. |
| `SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID` | Malformed `SpeakerEnrollmentBundle` (version, speakers, embeddings). |
| `SPEAKER_IDENTIFICATION_ENROLLMENT_DIM_MISMATCH` | Bundle `dim` ≠ current manager dim. |
| `SPEAKER_IDENTIFICATION_ENROLLMENT_MODEL_MISMATCH` | Bundle `modelKey` ≠ this SID instance's model key. |
| `SEGMENT_INVALID_STATE` | `segmentsOut` already holds segments; checked before the run, the same on both platforms. |
| `SEGMENT_INVALID_ARGUMENT` | Bad segment buffer id or invalid speech payload during staging. |
| `SEGMENT_BUFFER_NOT_FOUND` | Segment In/Out or staging live buffer id missing from the segment registry. |
| `FILEIO_*` | File / URI resolution for `FileSource` before or during detect/init. |
| `SPEAKER_EMBEDDING_CANCELLED` | The embedding computation was cancelled with `cancelSpeakerEmbedding`. |
| `SPEAKER_EMBEDDING_DESTROY_FAILED` | The native release failed for the extractor or manager. On both platforms, a destroy that runs out of memory rejects with `SPEAKER_EMBEDDING_OUT_OF_MEMORY`. |
| `SPEAKER_EMBEDDING_INTERNAL_ERROR` | An unexpected native failure. |
| `SPEAKER_EMBEDDING_INVALID_ARGUMENT` | A blank extractor or manager id, an init option that is not usable (wrong type, not whole, not finite, unknown `modelType` or `initMode`, required custom paths missing; invalid `customConfig` on the JS custom-path resolver; a missing `instanceId`, `managerId` or audio buffer id), or a manager `dim` that is not a whole number of at least 1. |
| `SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND` | No usable extractor or manager for the id: never initialized, destroyed natively, or (extractor) its re-init failed. A method of the SID object after its own `destroy()` throws `SPEAKER_IDENTIFICATION_DESTROYED` in JS instead (no native call). |
| `SPEAKER_EMBEDDING_INSTANCE_BUSY` | An init of the same extractor id (or a create of the same manager id) already runs, or a running use of its engine (or the release of a destroyed instance's engine) did not end within 10 s, for an init of any kind, a first one too; the engine is unchanged and still usable, try again later. A destroy is never busy. |

JS-side SID guards (message match, not always a native `code`): empty speaker name, name-list length mismatch / empty list entries, no audio buffers for `enroll`, no speech spans for `enrollOfflineSegments` / `verifyOfflineSegments`, enroll/import when the name already exists, enrollment bundle validation, and calls after `destroy()`.

## Persistence

Export reads the native manager (`listSpeakers` + `getEmbedding`). Each speaker is **one** averaged, L2-normalized row: `embeddings: [averagedRow]`. Import still calls `manager.add` and accepts older bundles with multiple clip rows (native averages them). A listed name without a readable vector rejects with `SPEAKER_IDENTIFICATION_ENROLL_INVALID_RESULT`. The SDK does not write files.

```ts
const bundle = await sid.exportEnrollments();
await saveJson('sid-enrollments.json', bundle);

const restored = await loadJson('sid-enrollments.json') as SpeakerEnrollmentBundle;
await sid.importEnrollments(restored);
// Name collision → throws. Overwrite with:
await sid.importEnrollments(restored, { replaceExisting: true });
```

**`SpeakerEnrollmentBundle`:** `{ version: 1, dim, modelKey?, speakers: { name, embeddings: number[][] }[] }`.

- `dim` must match the current manager (else `SPEAKER_IDENTIFICATION_ENROLLMENT_DIM_MISMATCH`).
- When both the bundle and this SID instance have a `modelKey`, a mismatch rejects with `SPEAKER_IDENTIFICATION_ENROLLMENT_MODEL_MISMATCH`.
- Export includes every name currently in the native manager (enroll, import, or low-level `add`).
- Native readout: [future-work/speaker-embedding-manager-upstream-export-import.md](future-work/speaker-embedding-manager-upstream-export-import.md).

## Patterns

### Interview turns (per-span enroll names)

VAD (or manual spans) produces speech segments. When the app already knows who spoke each turn, pass a **name list** aligned to the speech-span order:

1. Segment once into an `OfflineSegmentBuffer` (all speakers).
2. Build `string[]` with one enrolled name per non-empty speech span (same length as the speech-span count after skipping silence/empty rows). Duplicate names are fine — those embeddings are averaged under that speaker.
3. `enrollOfflineSegments(['alice', 'bob', 'alice', …], audio, vadSegs)`.
4. Later `labelOfflineSegments(audio, vadSegs, labeledOut)` (or a fuller timeline) to stamp predicted names on spans.

SID does **not** invent the name list; the app supplies who each span belongs to for enrollment. A single `string` still averages every speech span under one speaker when you do not need per-span naming.

### Buffer-first embeddings

PCM stays native via buffer ids. Identify / label / verify / enroll use combined native TMs (`identifySpeakerOffline` / `verifySpeakerOffline` / `enrollSpeakerOffline`) so embeddings stay off the JS product hot path. Low-level extract/search still move compact `dim` floats (~256) across the TurboModule when apps need raw vectors — not the full waveform.

## Out of scope

- `kind: 'diarization'` segment rows (see [diarization-offline.md](diarization-offline.md))
- Score / top-N search results
- In-place mutation of VAD segment buffers
- Enroll from a segment buffer **without** PCM audio
- Automatic file / cloud I/O for enrollment bundles (app-owned storage)

## Use case examples

<details>
<summary>Enroll speakers, then identify a query clip</summary>

Build a named gallery from enrollment WAVs, then resolve a new clip to the closest enrolled name.

```ts
import { createSpeakerIdentification } from 'react-native-sherpa-onnx/speaker-identification';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

const sid = await createSpeakerIdentification({
  modelSource: { kind: 'fs', path: '/path/to/speaker-embedding' },
});
const alice = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/alice.wav' });
const bob = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/bob.wav' });
const query = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/query.wav' });

await sid.enroll('alice', alice);
await sid.enroll('bob', bob);
const { name } = await sid.identify(query, { threshold: 0.5 });
console.log('best match', name);

await releasePipelineAudioBuffer(query);
await releasePipelineAudioBuffer(bob);
await releasePipelineAudioBuffer(alice);
await sid.destroy();
```

</details>

<details>
<summary>Verify a claimed speaker against a threshold</summary>

Use `verify` when the UI already claims an identity and you only need a boolean accept/reject.

```ts
const ok = await sid.verify('alice', query, { threshold: 0.5 });
console.log(ok ? 'accepted' : 'rejected');
```

</details>

<details>
<summary>Label an offline VAD timeline with enrolled names</summary>

Given speech spans from VAD (or another segmenter), `labelOfflineSegments` writes a named timeline into an empty segment buffer without mutating the input spans.

```ts
import {
  createEmptyOfflineSegmentBuffer,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

const labeledOut = await createEmptyOfflineSegmentBuffer({ sourceAudioBufferId: audio });
const { labeledCount, unknownCount } = await sid.labelOfflineSegments(
  audio,
  vadSegs,
  labeledOut,
  { threshold: 0.5 },
);
console.log({ labeledCount, unknownCount });
await releasePipelineSegmentBuffer(labeledOut);
```

</details>

## Example app


| ![Speaker identification: offline batch mode with embedding model choices](./images/example/speaker_identification_1.png) | ![Speaker identification: enrolled speakers and Enroll, Identify and Verify buttons](./images/example/speaker_identification_2.png) | ![Speaker identification: JSON export and import of enrolled speakers](./images/example/speaker_identification_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Speaker identification screen in offline batch mode — left: Offline batch selected with the embedding model choices and the initialized model; middle: the loaded audio buffer, the speaker name field, the Enroll, Identify and Verify buttons and the identify result; right: the export and import controls with the JSON buffer of the enrolled speakers.*


The monorepo example exposes **Speaker identification** (`example/src/screens/speaker-identification/SpeakerIdentificationScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#speaker-identification).

---

## See also

- [Pipeline audio buffers — offline](audiobuffer-offline.md)
- [Pipeline segment buffers — offline](segmentbuffer-offline.md) — speech payload `sid`
- [VAD streaming](vad-streaming.md) — speech boundaries (when)
- [Speaker Identification (live overload)](speaker-identification-live.md) — `labelLiveSegments`
- [Speaker diarization](diarization-offline.md) — anonymous clustering (offline shipped; shared embedding foundation)
- [Named diarization timeline](diarization-named-timeline.md) — map clusters to SID enrollments
- [Feature pipelines](feature-pipelines.md)
- [Model detect](model-detect.md)
- [Model setup](model-setup.md)
- [Download manager](download-manager.md) — `SpeakerEmbedding` category
- [Execution providers](execution-providers.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
