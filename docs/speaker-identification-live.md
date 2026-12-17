# Speaker Identification (live overload)

> **Live overload** — not a streaming SID model.
>
> Live audio is sliced by a mandatory segmentation policy; each committed utterance is labeled natively with the same offline speaker-embedding weights. There is no separate online/streaming speaker-ID model in sherpa-onnx.

## Introduction

On-device **named-speaker labeling** over a live mic or file stream. Each committed utterance is identified against the enrolled gallery and appended as labeled speech segments (`payload.source: 'sid'`). Enrollment stays offline.

Live uses **`labelLiveSegments`** (not an `identify` overload): it is the live counterpart of offline `labelOfflineSegments` (timeline → `segmentsOut`), whereas `identify` remains whole-clip → one name.

Import path: **`react-native-sherpa-onnx/speaker-identification`**.

Factory / detect / enrollment / models: [speaker-identification-offline.md](speaker-identification-offline.md#api-reference).

## Quick start

```ts
import {
  createSpeakerIdentification,
} from 'react-native-sherpa-onnx/speaker-identification';
import {
  createEmptyLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveSegmentBuffer,
  readLiveSegment,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

// Assume `sid` was created and speakers were enrolled offline (see offline SID doc).

const audioIn = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  channelCount: 1,
});
const labeledOut = await createEmptyLiveSegmentBuffer({
  sourceAudioBufferId: audioIn,
  spooling: { mode: 'on' },
  streamEvents: { segmentAppended: { enabled: true, minIntervalMs: 0 } },
  onSegmentAppended: async (e) => {
    const meta = await readLiveSegment(e);
    if (meta?.kind === 'speech' && meta.payload?.source === 'sid') {
      console.log('[sid]', e.startSample, e.endSample, meta.payload.speakerName);
    }
  },
});

const pipeline = await sid.labelLiveSegments(audioIn, labeledOut, {
  segmentation: {
    policy: {
      evaluator: 'speech_energy_silence',
      silenceThresholdMs: 500,
      energyThresholdDb: -40,
      minSegmentMs: 1000,
      maxSegmentMs: 120_000,
      hangoverMs: 300,
    },
  },
  threshold: 0.5,
  onLabeled: (e) => {
    console.log('[sid labeled]', e.segmentIndex, e.speakerName, `${e.durationUs / 1000} ms`);
  },
});

await startMicToLiveAudioBuffer(audioIn);
// … speak …
await stopMicToLiveAudioBuffer();
await finalizeLiveAudioBuffer(audioIn);
await pipeline.completed;

await releasePipelineSegmentBuffer(labeledOut);
await releasePipelineAudioBuffer(audioIn);
```

`finalizeLiveAudioBuffer(audioIn)` triggers terminal draining (detach segmentation with `flushFinal`, label remaining committed spans, finalize `labeledOut`, resolve `completed` with `reason: 'completed'`). Prefer that graceful path over an early `stop()` when the session ends naturally.

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`LiveAudioBuffer`](audiobuffer-streaming.md) | Mic / file ingest (offline path uses `OfflineAudioBuffer`) |
| **Segments in** | — (live) | Not used on live — SID attaches its own speech policy; offline `labelOfflineSegments` requires segments in |
| **Segments out** | [`LiveSegmentBuffer`](segmentbuffer-streaming.md) | Append while recording; offline uses `OfflineSegmentBuffer` |
| **Return** | `SpeakerIdentificationPipelineHandle` | Offline label returns `{ labeledCount, unknownCount }` |
| **Per-span callback** | `onLabeled` | Live: `SpeakerIdentificationLiveLabeledSegmentEvent` (no `totalSegments`); offline: `SpeakerIdentificationLabeledSegmentEvent` |
| **Engine** | Same `SpeakerIdentificationEngine` as offline | Enroll offline first, then `labelLiveSegments` |
| **Pipeline handle** | `SpeakerIdentificationPipelineHandle` | `stop` / `flush` / `reset` / `getStatus` / `completed` |

Mixed live/offline arguments throw `SPEAKER_IDENTIFICATION_INVALID_ARGUMENT`.

## Segmentation (Mandatory)

Live speaker identification must cut the incoming audio stream into committed utterances before each offline extract + search step. `options.segmentation.policy` is **required** (`PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` if missing or `mode !== 'auto'`). SID owns the segmentation attach — you do not pass a pre-built VAD segment buffer.

**Modes:** `'auto'` only (policy required). `'off'` / `'manual'` are not supported on the live path.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `speech_energy_silence` | ✅ **Default** | Energy / silence cuts for speaker spans |
| `speech_vad_model` | ✅ | Model-based speech cuts; pass VAD pack via policy `modelPath` |
| `continuous_frames` | ❌ | Fixed windows are a poor fit for speaker labeling |
| `speech_pyannote_segmentation` | ❌ | Not in SID live `supportedEvaluators` |

```ts
const pipeline = await sid.labelLiveSegments(audioIn, labeledOut, {
  segmentation: {
    policy: { evaluator: 'speech_energy_silence', silenceThresholdMs: 500, minSegmentMs: 1000 },
  },
  threshold: 0.5,
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Offline enrollment & label: [speaker-identification-offline.md](speaker-identification-offline.md).

## Models

Same packs as [speaker-identification-offline.md#models](speaker-identification-offline.md#models).

## Pipeline handle

Same control surface as other streaming / live-overload features ([streaming-pipelines-overview.md](streaming-pipelines-overview.md)):

| Method | Behavior |
| --- | --- |
| `stop()` | Stop labeling, flush remaining committed spans into `segmentsOut`, finalize the Out buffer (unless a newer start took the same buffer over), resolve `completed` with `reason: 'stopped'`. |
| `flush()` | Label **already-committed** spans. Does not force a mid-utterance cut; the open tail is emitted on `stop` / input finalize. |
| `reset()` | Clears progress counters on the handle (`chunksProcessed` / `unitsRead` / `unitsWritten`) while the pipeline remains running. |
| `getStatus()` | `{ pipelineId, isRunning, chunksProcessed, unitsRead, unitsWritten, error }` (`unitsRead` = samples consumed for extract, `unitsWritten` = labeled segments appended). |
| `completed` | Resolves on graceful input finalize (`reason: 'completed'`), `stop()` (`reason: 'stopped'`), or when the live segment output is finalized while the pipeline runs (`reason: 'outputFinalized'`). A second `labelLiveSegments` on the same engine stops the running pipeline (`reason: 'stopped'`) and then starts; if the old one has not stopped after the wait, the new start rejects with `SPEAKER_IDENTIFICATION_PIPELINE_ALREADY_RUNNING`. When the new start writes to the same `segmentsOut`, the replaced pipeline leaves that buffer open (the new one finalizes it at its end); with another `segmentsOut` the replaced pipeline finalizes its own. Rejects on fatal labeling errors with the module code of the failure (`PIPELINE_FAILED` only when native sends no code). |

## API reference

Factory, detection, enrollment, and model init are the same as offline — see [speaker-identification-offline.md](speaker-identification-offline.md#api-reference).

### `sid.labelLiveSegments(audioIn, segmentsOut, options)`

Starts a live overload pipeline: attaches speech segmentation to `audioIn`, labels each committed utterance via offline extract + search, and appends results to `segmentsOut`. Returns a pipeline handle.

```ts
labelLiveSegments(
  audioIn: LiveAudioBufferIdSource,
  segmentsOut: LiveSegmentBufferIdSource,
  options: SpeakerIdentificationLiveLabelOptions
): Promise<SpeakerIdentificationPipelineHandle>;
```

**Constraints:** both buffers must be live; `segmentation.policy` required (`speech_energy_silence` or `speech_vad_model`).

```ts
const pipeline = await sid.labelLiveSegments(audioIn, labeledOut, {
  segmentation: {
    policy: { evaluator: 'speech_energy_silence', silenceThresholdMs: 500, minSegmentMs: 1000 },
  },
  threshold: 0.5,
  onLabeled: (e) => console.log(e.segmentIndex, e.speakerName),
});
```

## Optional `targetSegmentBuffer`

Pass a **live** segment buffer (`seg_live_*`) as `segmentsOut` to append labeled speech. Offline segment buffer ids are rejected (`SPEAKER_IDENTIFICATION_INVALID_ARGUMENT`).

## Speech payload (`source: 'sid'`)

Same contract as offline — each labeled utterance appended to `segmentsOut` is `kind: 'speech'` with `{ source: 'sid', speakerName }` (`speakerName` is `null` when unknown). Full shape: [speaker-identification-offline.md#speech-payload-source-sid](speaker-identification-offline.md#speech-payload-source-sid).

You can also subscribe via `createEmptyLiveSegmentBuffer({ onSegmentAppended })` in addition to `options.onLabeled`.

## Pipeline composition

```mermaid
flowchart LR
  A[LiveAudioBuffer] --> B[labelLiveSegments]
  B --> C[attachSegmentationEngine]
  C --> D[committed speech spans]
  D --> E[extract + search]
  E --> F[LiveSegmentBuffer source sid]
```

Typical upstream: mic / file ingest into `LiveAudioBuffer`.
Typical downstream: UI timeline from `onLabeled` / `onSegmentAppended`, or finalize live segment Out → offline segment buffer for export.

More patterns: [feature-pipelines.md#speaker-identification-live-patterns](feature-pipelines.md#speaker-identification-live-patterns).


## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onLabeled` | `SpeakerIdentificationLiveLabeledSegmentEvent` | after each committed span is identified | feature callback — already includes `speakerName` / ranges (no buffer pull) |
| `onSegmentAppended` | `LiveSegmentBufferSegmentAppendedEvent` (notify scalars) | labeled segment appended to `labeledOut` | optional; set on `createEmptyLiveSegmentBuffer`; **no `payload` on the event** — pull with `readLiveSegment` |

`onLabeled` is the usual product path (already materializes the SID fields you need). Raw buffer observation is **notify + pull**. Canonical detail: [segmentbuffer-streaming — Committed segments](segmentbuffer-streaming.md#committed-segments-onsegmentappended-notify--pull).

Shapes: [Types](#types) · offline result fields: [speaker-identification-offline.md](speaker-identification-offline.md#types).

```ts
import {
  createEmptyLiveSegmentBuffer,
  readLiveSegment,
} from 'react-native-sherpa-onnx/segmentbuffer';

const labeledOut = await createEmptyLiveSegmentBuffer({
  sourceAudioBufferId: audioIn,
  streamEvents: { segmentAppended: { enabled: true, minIntervalMs: 0 } },
  onSegmentAppended: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`#${e.segmentIndex}`, e.startSample, e.endSample);

    // only when you need richness (SID payload):
    const meta = await readLiveSegment(e);
    if (meta?.kind === 'speech' && meta.payload?.source === 'sid') {
      console.log('speaker', meta.payload.speakerName);
    }
  },
});

await sid.labelLiveSegments(audioIn, labeledOut, {
  segmentation: { policy: { evaluator: 'speech_energy_silence', minSegmentMs: 1000 } },
  threshold: 0.5,
  // feature callback — already includes speakerName (no pull):
  onLabeled: (e) => console.log(e.segmentIndex, e.speakerName, e.durationUs),
});
```

## Types

### Live-only SID types (`react-native-sherpa-onnx/speaker-identification`)

| Type | Description |
| --- | --- |
| `SpeakerIdentificationLiveLabelOptions` | Mandatory `segmentation.policy`; optional `threshold`, `onLabeled` |
| `SpeakerIdentificationLiveLabeledSegmentEvent` | Per-span live callback: `segmentIndex`, ranges, `durationUs`, `speakerName`, `confidence?` (no `totalSegments`) |
| `SpeakerIdentificationPipelineHandle` | Extends `StreamingPipelineHandle` + `instanceId` — live run control surface |
| `StreamingPipelineCompletion` | `{ reason: 'completed' \| 'outputFinalized' \| 'stopped' }` from `completed` |
| `StreamingPipelineStatus` | Snapshot from `getStatus()` |

Engine, detect, enrollment, and offline result types: [speaker-identification-offline.md](speaker-identification-offline.md#types).

## Error codes

- Import `SpeakerIdentificationErrorCode` as a type from `react-native-sherpa-onnx/speaker-identification` for the corresponding code strings. It includes errors from the underlying embedding engine.

| Code / token | Typical reason |
| --- | --- |
| `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` | Missing `segmentation` / `policy`, or `mode !== 'auto'`. Also when `attachedSegmentationEngineId` or `segmentLiveBufferId` is missing. |
| `SPEAKER_IDENTIFICATION_INVALID_ARGUMENT` | Non-live audio or segment Out (use offline `labelOfflineSegments` instead), or `onLabeled` provided but not a function. |
| `SPEAKER_IDENTIFICATION_DESTROYED` | A method was called after `destroy()`. |
| `SPEAKER_IDENTIFICATION_BUFFER_NOT_FOUND` | A live audio or segment buffer id is unknown or released. |
| `SPEAKER_IDENTIFICATION_BUFFER_KIND_MISMATCH` | A buffer is not the required kind. |
| `SPEAKER_IDENTIFICATION_BUFFER_NOT_RECORDING` | The live audio input or live segment output is not recording. |
| `SPEAKER_IDENTIFICATION_PIPELINE_ALREADY_RUNNING` | A running pipeline of this engine did not stop in time to be replaced (the new start does not run). |
| `SEGMENTATION_BUFFER_NOT_RECORDING` | With `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches. |
| `AUDIO_BUFFER_INVALIDATED` | The live audio buffer passed as input was moved into an offline buffer and is no longer valid when the pipeline starts; the start rejects and nothing runs (the buffer is reported as moved, not as not found). `completed` rejects with it too when the input is released while it still records (the pipeline ends instead of waiting). |
| `SPEAKER_IDENTIFICATION_INSTANCE_NOT_FOUND` | Live start: the embedding extractor has no usable engine in the shared native registry (never initialized, destroyed natively or its re-init failed; both platforms). A destroy or re-init of the extractor (or of the manager) during a running pipeline ends it as `stopped`. A method of an engine object after its own `destroy()` throws `SPEAKER_IDENTIFICATION_DESTROYED` in JS instead (no native call). |
| `SPEAKER_IDENTIFICATION_MANAGER_NOT_FOUND` | Live start: the embedding manager has no usable engine in the shared native registry (both platforms). |
| `SPEAKER_IDENTIFICATION_LABEL_FAILED` | Segmentation engine did not produce an internal segment buffer, the start failed, or a labeling run failed. |
| `SPEAKER_IDENTIFICATION_OUT_OF_MEMORY` | A labeling run ran out of memory (Android also maps the extractor's out-of-memory code to it); the pipeline ends fatally. |
| `PIPELINE_FAILED` | Fallback `code` of `completed` for a fatal labeling error when native sends no module code. |
| `SPEAKER_EMBEDDING_*` / `SEGMENT_*` | Same native / segment codes as [offline SID](speaker-identification-offline.md#error-codes). |

## Use case examples

<details>
<summary>Label live utterances while the mic is still open</summary>

After offline enrollment, start `labelLiveSegments` and feed the mic. `onLabeled` / `onSegmentAppended` update the timeline before you finalize or await `completed`.

```ts
import { createSpeakerIdentification } from 'react-native-sherpa-onnx/speaker-identification';
import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveSegmentBuffer,
  readLiveSegment,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

// Assume `sid` is created and speakers were enrolled offline.
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const labeledOut = await createEmptyLiveSegmentBuffer({
  sourceAudioBufferId: audioIn,
  spooling: { mode: 'on' },
  onSegmentAppended: async (e) => {
    const meta = await readLiveSegment(e);
    if (meta?.kind === 'speech' && meta.payload?.source === 'sid') {
      console.log(meta.payload.speakerName, e.startSample, e.endSample);
    }
  },
});

const pipeline = await sid.labelLiveSegments(audioIn, labeledOut, {
  segmentation: {
    policy: {
      evaluator: 'speech_energy_silence',
      silenceThresholdMs: 500,
      energyThresholdDb: -40,
      minSegmentMs: 1000,
      maxSegmentMs: 120_000,
      hangoverMs: 300,
    },
  },
  threshold: 0.5,
  onLabeled: (e) => console.log('labeled', e.speakerName, e.durationUs),
});

await startMicToLiveAudioBuffer(audioIn);
await new Promise((r) => setTimeout(r, 30_000));
await stopMicToLiveAudioBuffer();
await finalizeLiveAudioBuffer(audioIn);
await pipeline.completed;

await releasePipelineSegmentBuffer(labeledOut);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>Enroll offline, then switch the same engine to live labeling</summary>

Build the gallery with offline enrollments first; live labeling reuses those embeddings without waiting for a whole-clip `identify`.

```ts
import { createSpeakerIdentification } from 'react-native-sherpa-onnx/speaker-identification';
import { createOfflineAudioBufferFromFile } from 'react-native-sherpa-onnx/audiobuffer';

const sid = await createSpeakerIdentification({
  modelSource: { kind: 'fs', path: '/path/to/speaker-embedding' },
});
const alice = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/alice.wav' });
const bob = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/bob.wav' });
await sid.enroll('alice', alice);
await sid.enroll('bob', bob);

// Then start labelLiveSegments(audioIn, labeledOut, { segmentation, threshold }) as above —
// named labels stream in while mic/file audio is still being captured.
```

</details>

<details>
<summary>Finalize input, await completion, then read the labeled timeline</summary>

Graceful teardown drains the last utterance into `labeledOut`; only then iterate segments for export/UI freeze-frames.

```ts
await stopMicToLiveAudioBuffer();
await finalizeLiveAudioBuffer(audioIn);
await pipeline.completed;
// labeledOut now holds the full sid timeline for this session
await releasePipelineSegmentBuffer(labeledOut);
await releasePipelineAudioBuffer(audioIn);
await sid.destroy();
```

</details>

## Example app


| ![Speaker identification: offline batch mode with embedding model choices](./images/example/speaker_identification_1.png) | ![Speaker identification: enrolled speakers and Enroll, Identify and Verify buttons](./images/example/speaker_identification_2.png) | ![Speaker identification: JSON export and import of enrolled speakers](./images/example/speaker_identification_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Speaker identification screen (same screenshots as the offline page, shown in offline batch mode) — left: the processing mode switch with the embedding model choices and the initialized model; middle: the loaded audio buffer, the speaker name field, the Enroll, Identify and Verify buttons and the identify result; right: the export and import controls with the JSON buffer of the enrolled speakers.*


The monorepo example exposes **Speaker identification** (`example/src/screens/speaker-identification/SpeakerIdentificationScreen.tsx`, live overload toggle) as a developer showcase for this API. See [example/README.md](../example/README.md#speaker-identification).

---

## See also

- [Speaker Identification (offline)](speaker-identification-offline.md) — enroll / identify / offline label
- [Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)
- [Segmentation engine](segmentation-engine.md)
- [Pipeline audio buffers — streaming](audiobuffer-streaming.md)
- [Pipeline segment buffers — live / streaming](segmentbuffer-streaming.md)
- [Feature pipelines](feature-pipelines.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
