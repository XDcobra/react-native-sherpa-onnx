# Segmentation engine (`segment`)

Segmentation is the SDK's cross-feature boundary layer for splitting text/audio into bounded chunks and linking speech segments to text segments.

**Import path:** `react-native-sherpa-onnx/segment`

## Introduction

Many models in this SDK are offline-first or offline-only. Running one large offline pass over long recordings can push device memory too high and trigger OOM on low-memory hardware.

The segmentation engine mitigates that by splitting work into smaller segments and running the offline feature repeatedly on bounded chunks. This reduces peak RAM, but quality can be slightly lower than one monolithic offline pass. The tradeoff is intentional for stability and feasibility on mobile devices.

Use this guide as the canonical reference for:

- Engine lifecycle (`attachSegmentationEngine`/`detachSegmentationEngine`)
- Segment materialization and reads (`segmentOfflineBuffer`, `getSegments`)
- Cross-domain linking (`SegmentLink`, `SegmentLinkMap`)

Related docs:

- Memory planning and OOM: [memory-and-models.md](./memory-and-models.md)
- Buffer contracts: [audiobuffer-offline.md](./audiobuffer-offline.md), [textbuffer-offline.md](./textbuffer-offline.md), [segmentbuffer-offline.md](./segmentbuffer-offline.md)
- Feature integration points: [stt-offline.md](./stt-offline.md), [tts-offline.md](./tts-offline.md), [enhancement-offline.md](./enhancement-offline.md), [punctuation-offline.md](./punctuation-offline.md), [separation-offline.md](./separation-offline.md)

### Segmentation modes used by feature APIs

Features (STT, TTS, enhancement, punctuation, …) pass **`segmentation`** on their own API — **not** only via `segment`. Per-feature **`mode`**, **`policy`**, and limits are documented under **`## Segmentation`** in each guide.

**Modes (overview):** `off` = one-shot; `manual` = you commit boundaries (streaming where supported); `auto` = engine + `policy`. Offline features in `src/` often only `off`/`auto`; streaming often `off`/`manual`/`auto`.

**Offline runs (STT, enhancement, separation, punctuation, TTS)** share these options next to `segmentation`:

| Option | Meaning |
| --- | --- |
| `errorRecovery`, `maxRetriesPerSegment`, `retryExhaustedFallback` | What happens when a segment fails |
| `onProgress` | Called at the start of each segment and retry. Audio input adds `currentSegmentStartUs` / `currentSegmentEndUs` (position in the input, µs) |
| `signal` | `AbortSignal`. Checked before the run and before each segment and retry. Currently a cancel takes effect between segments; a segment that is already running finishes. Rejects with `code: 'ORCHESTRATION_CANCELLED'`, `name: 'AbortError'` |

A cancel that takes effect rejects with an error whose `name` is `'AbortError'`. The `code` is `ORCHESTRATION_CANCELLED`, or the feature's cancelled code: `TTS_CANCELLED`, `DIARIZATION_CANCELLED`, `OCR_CANCELLED`, `SPEAKER_EMBEDDING_CANCELLED`, `VIDEO_CANCELLED`, `AUDIO_SAVE_CANCELLED`, `PDF_CANCELLED`, `IMAGE_CANCELLED`, `FILEIO_CANCELLED`, `DOWNLOAD_CANCELLED`, `DOCUMENT_CANCELLED`, `AUDIO_PEAKS_CANCELLED` or `DECODE_CANCELLED`.

### Evaluators (domain & behavior)

Policies are **domain-specific**: only **text** evaluators go on text buffers; only **speech** evaluators on speech buffers. Wrong domain → `SEGMENTATION_POLICY_INVALID`.

Offline speech segmentation (and the offline audio pipelines and offline VAD that use it) reads the audio buffer as one mono stream: a multi-channel offline buffer rejects with `AUDIO_INVALID_ARGUMENT`. Decode with `forceMono: true` (the default) first; see [audiobuffer-offline.md](./audiobuffer-offline.md).

| Evaluator | Offline (`segmentOfflineBuffer`) | Live (`attachSegmentationEngine`) | Behavior |
| --- | --- | --- | --- |
| `text_synthetic_auto` | ✅ Text | ✅ Text | **Offline:** forward scan — delimiter first ([delimiters below](#text-sentenceboundary-delimiters)), else `maxLengthChars`. **Live:** commit at **last** delimiter or length cap in partial. |
| `text_punctuation_assisted` | ✅ Text; needs `policy.punctuationInstanceId` | ✅ Text; needs `policy.punctuationInstanceId` | Punctuation pass (`punctuationInstanceId`), then same split as `text_synthetic_auto`. Missing instance → `SEGMENTATION_POLICY_PUNCTUATION_INSTANCE_NOT_FOUND`. |
| `speech_energy_silence` | ✅ Speech | ✅ Speech | Spans from energy + silence (`silenceThresholdMs`, `energyThresholdDb`, `minSegmentMs`, `maxSegmentMs`, `hangoverMs`). No VAD ONNX. |
| `speech_vad_model` | ✅ Speech; needs VAD model config | ✅ Speech; needs VAD model config | Spans from VAD ONNX. **Auto:** `modelPath` (**`FileSource`**) — JS runs **`detectVadModel`**, then native uses resolved `.onnx` + `modelType`. **Custom:** `initMode: 'custom'`, concrete `modelType` (`silero_vad` / `ten_vad`), `customConfig.model` — no detect (same VAD keys as [`createStreamingVad`](vad-streaming.md)). Runtime fields: `vadThreshold`, `vadMinSpeechMs`, `vadMinSilenceMs`, `provider`, … |
| `speech_pyannote_segmentation` | ✅ Speech; needs pyannote/reverb model | ❌ Live attach → `SEGMENTATION_POLICY_INVALID` / JS guard | Disjoint **union** speech spans from pyannote/reverb ONNX (shared diarization layers 1–3; no embedding/clustering). `modelPath` (**`FileSource`**) — JS runs **`detectDiarizationModel`**. Optional: `windowShiftRatio`, `minDurationOnMs`, `minDurationOffMs` (ms). Payload `{ source: 'pyannote' }`. Overlap / who-spoke-when stays on [`createDiarization`](diarization-offline.md). |
| `continuous_frames` | ❌ Offline → `SEGMENTATION_POLICY_INVALID_FOR_OFFLINE` | ✅ Speech | Frame checkpoints (`checkpointIntervalMs`). |

### Text `sentenceBoundary` delimiters

For `text_synthetic_auto` and `text_punctuation_assisted`, when `sentenceBoundary` is **true**, splitting uses Unicode-aware scanning (not ASCII-only). Boundary characters include:

- Latin / common: `.` `!` `?` `;` `:` and newline
- CJK (full-width sentence punctuation): U+3002 `。` · U+FF01 `！` · U+FF1F `？` · U+FF61 `｡`
- Arabic question mark: U+061F `؟`
- Devanagari sentence marks: U+0964 `।` · U+0965 `॥`

Optional **`sentenceBoundaryChars`** (`string[]`, non-empty after validation) replaces the default delimiter list entirely (no merge).

### Live overload integration

The segmentation engine is the core runtime for the **Live Overload** feature. When an offline-only model (like Whisper or CT-Transformer) is used for live transcription or synthesis, the SDK automatically attaches a segmentation engine to the input live buffer. This engine is responsible for splitting the continuous live stream into discrete segments that the monolithic offline model can process.

For this reason, `segmentation.policy` is **mandatory** when using `createStt`, `createTts`, `createPunctuation`, or `createEnhancement` with live buffers. See the [Live overload overview](migration/liveOverload/live_overload_overview.md) for architectural details.

## Quick start

```ts
import {
  segmentOfflineBuffer,
  getSegments,
  createSegmentLinkMap,
  addSegmentLink,
  getAllSegmentLinks,
} from 'react-native-sherpa-onnx/segment';
import { createEmptyOfflineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';
import { createOfflineTextBufferFromText } from 'react-native-sherpa-onnx/textbuffer';

const offlineAudio = await createEmptyOfflineAudioBuffer({ sampleRate: 16000 });
// Pre-fill offline text in one step (`appendOfflineText` is not a public JS export).
const offlineText = await createOfflineTextBufferFromText(
  'Hello world. This is a long paragraph that should be split.'
);

// Materialize text segments (domain='text') for offline text buffer.
await segmentOfflineBuffer(offlineText, {
  evaluator: 'text_synthetic_auto',
  sentenceBoundary: true,
  maxLengthChars: 500,
});

// Materialize speech segments (domain='speech') for offline audio buffer.
await segmentOfflineBuffer(offlineAudio, {
  evaluator: 'speech_energy_silence',
  silenceThresholdMs: 500,
  energyThresholdDb: -40,
  minSegmentMs: 1000,
  maxSegmentMs: 30000,
  hangoverMs: 300,
});

const textSegments = await getSegments(offlineText, 0, 128);
const speechSegments = await getSegments(offlineAudio, 0, 128);

// Link map lets you persist relationships between text and speech segments.
const linkMap = await createSegmentLinkMap({
  textBufferId: offlineText.bufferId,
  audioBufferId: offlineAudio.bufferId,
});

if (textSegments.length > 0 && speechSegments.length > 0) {
  await addSegmentLink(linkMap, {
    textSegmentId: textSegments[0]!.segmentId,
    speechSegmentId: speechSegments[0]!.segmentId,
    linkType: 'alignment',
    confidence: 0.95,
  });
}

const links = await getAllSegmentLinks(linkMap, 0, 64);
console.log('links:', links.length);
```

## API reference

### Engine lifecycle

#### `attachSegmentationEngine(buffer, config)`

```ts
function attachSegmentationEngine(
  buffer: PipelineTextBufferIdSource | PipelineAudioBufferIdSource,
  config: SegmentationConfig
): Promise<SegmentationEngineRef>;
```

```ts
const engine = await attachSegmentationEngine(liveTextBuffer, {
  policy: { evaluator: 'text_synthetic_auto', maxLengthChars: 500 },
});
```

Attaches a native engine to a live text/audio buffer. The buffer must be live (`txt_live_*` or `live_*`) and still recording. An unknown or released id rejects with `SEGMENTATION_BUFFER_NOT_FOUND`, another kind with `SEGMENTATION_BUFFER_KIND_MISMATCH`, and a finalized buffer with `SEGMENTATION_BUFFER_NOT_RECORDING`.

#### `detachSegmentationEngine(engine, options?)`

```ts
function detachSegmentationEngine(
  engine: SegmentationEngineRef | string,
  options?: { flushFinal?: boolean }
): Promise<void>;
```

```ts
await detachSegmentationEngine(engine, { flushFinal: true });
```

Detaches the engine and optionally flushes final pending boundaries.

#### `getSegmentationEngineInfo(engine)`

```ts
function getSegmentationEngineInfo(
  engine: SegmentationEngineRef | string
): Promise<SegmentationEngineInfo>;
```

```ts
const info = await getSegmentationEngineInfo(engine);
console.log(info.state, info.totalSegmentsCommitted);
```

Returns state, attached buffer id, domain, policy, and counters for observability. The resolved policy includes the same settings on Android and iOS, including VAD model types and any punctuation instance id.

### Offline segmentation entrypoint

#### `segmentOfflineBuffer(buffer, policy)`

```ts
function segmentOfflineBuffer(
  buffer: PipelineTextBufferIdSource | PipelineAudioBufferIdSource,
  policy: SegmentationPolicy
): Promise<SegmentBufferRef>;
```

```ts
const ref = await segmentOfflineBuffer(offlineAudioBuffer, {
  evaluator: 'speech_vad_model',
  modelPath: { kind: 'fs', path: '/models/sherpa-onnx-silero-vad' },
  vadThreshold: 0.5,
  vadMinSpeechMs: 250,
  vadMinSilenceMs: 200,
});
```

Materializes segments for offline text/audio. The native offline text result includes an empty segment list when there are no segments. For `speech_vad_model`, pass either auto `modelPath` (**`FileSource`**) or custom `initMode: 'custom'` with `customConfig.model` — see [Custom model path](#custom-model-path-initmode-custom) below. For `speech_pyannote_segmentation`, pass `modelPath` (**`FileSource`**) to a pyannote/reverb pack; JS resolves via **`detectDiarizationModel`**. Live attach of pyannote is rejected (offline-only).

The VAD's `provider` is a [`ProviderRequest`](execution-providers.md#providerrequest) like the one of `createStreamingVad` (`'cpu'` by default): a string is one attempt, a list is tried in order, nothing is added. When no attempt creates the VAD the call rejects with `VAD_PROVIDER_FAILED` (the last attempt was not cpu; `error.userInfo` is `{ provider, phase: 'init', attempts }`) or `VAD_OUT_OF_MEMORY` (`userInfo.attempts`); a failure whose last attempt was cpu, or that happened before the first attempt, stays `SEGMENTATION_POLICY_MODEL_UNAVAILABLE` (`userInfo.attempts`, empty before the first attempt). An invalid request is `PROVIDER_INVALID_REQUEST`.

## Custom model path (`initMode: 'custom'`)

Policy-level custom path — **no engine init**. Concept: [model-detect.md — Init modes](model-detect.md#init-modes-auto-vs-custom). Applies to **`speech_vad_model`** only (on `segmentOfflineBuffer` / `attachSegmentationEngine` policy).

| `modelType` | Custom-init keys | Validate category |
| --- | --- | --- |
| `silero_vad`, `ten_vad` | `model` | `vad` (reuses [VAD customConfig](../src/vad/customConfig.ts)) |

```ts
await segmentOfflineBuffer(offlineAudioBuffer, {
  evaluator: 'speech_vad_model',
  initMode: 'custom',
  modelType: 'silero_vad',
  customConfig: {
    model: { kind: 'fs', path: '/data/models/silero_vad.onnx' },
  },
  vadThreshold: 0.5,
});
```

Auto mode (default): pass `modelPath` (`FileSource`) — SDK runs `detectVadModel` before native.

### Live text helpers

#### `setPartial(buffer, text)`

```ts
function setPartial(buffer: PipelineTextBufferIdSource, text: string): Promise<void>;
```

```ts
await setPartial(liveTextBuffer, 'working draft...');
```

Replaces the current live text partial. Works only with live text buffers.

#### `appendPartial(buffer, text)`

```ts
function appendPartial(
  buffer: PipelineTextBufferIdSource,
  text: string
): Promise<void>;
```

```ts
await appendPartial(liveTextBuffer, ' more text');
```

Appends to the current live text partial. Works only with live text buffers.

#### `commitSegment(buffer, options?)`

```ts
function commitSegment(
  buffer: PipelineTextBufferIdSource | PipelineAudioBufferIdSource,
  options?: CommitSegmentOptions
): Promise<Segment>;
```

```ts
const segment = await commitSegment(liveAudioBuffer, {
  reason: 'manual_commit',
  source: 'manual',
});
```

Commits one segment from live partial state. Fails when segmentation is disabled (`mode='off'`) or no uncommitted content exists.

### Segment reads and handles

#### `getSegmentBuffer(buffer)`

```ts
function getSegmentBuffer(
  buffer: SegmentBufferSource
): Promise<SegmentBufferRef>;
```

```ts
const segRef = await getSegmentBuffer(offlineAudioBuffer);
console.log(segRef.segmentBufferId, segRef.domain);
```

Resolves the canonical segment buffer reference for text/speech sources.

#### `getSegments(buffer, startIndex?, maxCount?)`

```ts
function getSegments(
  buffer: SegmentBufferSource,
  startIndex?: number,
  maxCount?: number
): Promise<Segment[]>;
```

```ts
const items = await getSegments(segRef, 0, 64);
```

Reads text or speech segments from the resolved source. Throws `SEGMENT_INDEX_OUT_OF_RANGE` on invalid windows.

**`reason` / `source` / `createdAtMs`:** Segments produced by engines (for example offline `segmentOfflineBuffer` with `speech_vad_model` / `speech_pyannote_segmentation`, or streaming VAD writing into a pipeline segment buffer) carry the native annotation on each row — typically `vad_boundary` / `pyannote_boundary`, `length_limit` when a max-duration policy splits a span, or `finalize` at end-of-input. **`manual_commit` applies to explicit `commitSegment(...)` calls only.** Optional `source` and `createdAtMs` are included when the bridge provides them.

#### `getSegmentCount(buffer)`

```ts
function getSegmentCount(
  buffer: SegmentBufferSource
): Promise<number>;
```

```ts
const count = await getSegmentCount(segRef);
```

Returns total segment count for the resolved source.

### SegmentLinkMap lifecycle and writes

#### `createSegmentLinkMap(options?)`

```ts
function createSegmentLinkMap(options?: {
  textBufferId?: string;
  audioBufferId?: string;
}): Promise<SegmentLinkMapRef>;
```

```ts
const map = await createSegmentLinkMap({ textBufferId, audioBufferId });
```

Creates a native-held map for cross-domain links.

#### `addSegmentLink(linkMap, link)`

```ts
function addSegmentLink(
  linkMap: SegmentLinkMapRef | string,
  link: {
    textSegmentId: string;
    speechSegmentId: string;
    linkType: SegmentLinkType;
    confidence?: number;
    meta?: Record<string, unknown>;
  }
): Promise<SegmentLink>;
```

```ts
await addSegmentLink(map, {
  textSegmentId: 'txtseg_1',
  speechSegmentId: 'spseg_1',
  linkType: 'proportional',
});
```

Adds one typed link between a text and speech segment.

#### `addSegmentLinks(linkMap, links)`

```ts
function addSegmentLinks(
  linkMap: SegmentLinkMapRef | string,
  links: Array<{
    textSegmentId: string;
    speechSegmentId: string;
    linkType: SegmentLinkType;
    confidence?: number;
    meta?: Record<string, unknown>;
  }>
): Promise<SegmentLink[]>;
```

```ts
await addSegmentLinks(map, [
  { textSegmentId: 'txtseg_1', speechSegmentId: 'spseg_1', linkType: 'alignment' },
  { textSegmentId: 'txtseg_2', speechSegmentId: 'spseg_2', linkType: 'alignment' },
]);
```

Batch variant for link insertion.

#### `removeSegmentLink(linkMap, linkId)`

```ts
function removeSegmentLink(
  linkMap: SegmentLinkMapRef | string,
  linkId: string
): Promise<void>;
```

```ts
await removeSegmentLink(map, linkId);
```

Removes a link by id. Missing ids are ignored by native stores.

#### `releaseSegmentLinkMap(linkMap)`

```ts
function releaseSegmentLinkMap(
  linkMap: SegmentLinkMapRef | string
): Promise<void>;
```

```ts
await releaseSegmentLinkMap(map);
```

Releases native map resources. Call when links are no longer needed.

### SegmentLinkMap queries

#### `getSpeechSegmentsForText(linkMap, textSegmentId)`

```ts
function getSpeechSegmentsForText(
  linkMap: SegmentLinkMapRef | string,
  textSegmentId: string
): Promise<SegmentLink[]>;
```

```ts
const speechLinks = await getSpeechSegmentsForText(map, textSegmentId);
```

Returns all links whose source text segment matches the given id.

#### `getTextSegmentsForSpeech(linkMap, speechSegmentId)`

```ts
function getTextSegmentsForSpeech(
  linkMap: SegmentLinkMapRef | string,
  speechSegmentId: string
): Promise<SegmentLink[]>;
```

```ts
const textLinks = await getTextSegmentsForSpeech(map, speechSegmentId);
```

Returns all links whose speech segment matches the given id.

#### `getAllSegmentLinks(linkMap, startIndex?, maxCount?)`

```ts
function getAllSegmentLinks(
  linkMap: SegmentLinkMapRef | string,
  startIndex?: number,
  maxCount?: number
): Promise<SegmentLink[]>;
```

```ts
const page = await getAllSegmentLinks(map, 0, 100);
```

Reads a paged list of links.

#### `getSegmentLinkCount(linkMap)`

```ts
function getSegmentLinkCount(
  linkMap: SegmentLinkMapRef | string
): Promise<number>;
```

```ts
const total = await getSegmentLinkCount(map);
```

Returns the current number of links in the map.

#### `getSegmentLinkMapInfo(linkMap)`

```ts
function getSegmentLinkMapInfo(
  linkMap: SegmentLinkMapRef | string
): Promise<SegmentLinkMapInfo>;
```

```ts
const mapInfo = await getSegmentLinkMapInfo(map);
console.log(mapInfo.linkCount);
```

Returns map metadata (`linkMapId`, `linkCount`, optional associated buffer ids).

## Types and constants

```ts
import type {
  SegmentationPolicy, // evaluator + tuning
  SegmentationConfig, // { policy? } for attachSegmentationEngine
  SegmentationEngineRef, // { engineId } handle from attach
  SegmentationEngineInfo, // state from getSegmentationEngineInfo
  SegmentationEvaluator, // policy.evaluator discriminator
  SegmentationMode, // off | manual | auto (feature/runtime wiring)
  Segment, // TextSegment | SpeechSegment
  SegmentBufferSource, // segment reference or a pipeline text, audio, or segment buffer
  TextSegment,
  SpeechSegment,
  SegmentDomain,
  SegmentReason,
  SegmentSource,
  SegmentLink, // cross-domain link record
  SegmentLinkMapRef, // lightweight handle to native-held map
  SegmentLinkMapInfo, // getSegmentLinkMapInfo result
  SegmentLinkType, // alignment / proportional / vad_assisted / ...
  ValidateSegmentationOptions, // options for validateSegmentationConfig
} from 'react-native-sherpa-onnx/segment';

import {
  SegmentBufferRef, // resolved segment buffer handle (domain + parent ids)
  CommitSegmentOptions, // metadata for manual segment commits
  isTextSegment, // type guard for TextSegment
  isSpeechSegment, // type guard for SpeechSegment
  validateSegmentationConfig, // feature-level mode/policy validation
  attachSegmentationEngine, // attach engine to live text/audio
  detachSegmentationEngine, // detach engine and optional final flush
  getSegmentationEngineInfo, // runtime state for an attached engine
  segmentOfflineBuffer, // materialize offline text/speech segments
  setPartial, // replace live text partial
  appendPartial, // append to live text partial
  commitSegment, // commit one live segment from current state
  getSegmentBuffer, // resolve canonical segment buffer ref
  getSegments, // read paged segments
  getSegmentCount, // read total segment count
  createSegmentLinkMap, // allocate native link map
  addSegmentLink, // add one link
  addSegmentLinks, // add many links
  removeSegmentLink, // remove one link by id
  getSpeechSegmentsForText, // query links by text segment id
  getTextSegmentsForSpeech, // query links by speech segment id
  getAllSegmentLinks, // paged full-link scan
  getSegmentLinkCount, // total link count
  getSegmentLinkMapInfo, // link-map metadata
  releaseSegmentLinkMap, // free link-map resources
  segmentFromJson, // JSON → Segment
  segmentToJson, // Segment → detached plain JSON object
  segmentLinkFromJson,
  segmentLinkToJson,
  validateSegment, // runtime validation helper
  validateSegmentLink,
} from 'react-native-sherpa-onnx/segment';
```

`segmentToJson` returns a detached object. Metadata accepts plain records, arrays,
strings, booleans, finite numbers and `null`. Nested `Date` values become ISO strings
or `null` for invalid dates. Unsupported values such as `undefined`, `BigInt`,
non-finite numbers and circular references throw an SDK error with code `SEGMENT_INVALID`.

### Additional exported types

- `NonSpeechVadSegmentationPolicy` — Policy variants other than speech VAD.
- `SpeechVadModelAuto`, `SpeechVadModelCustom`, `SpeechVadModelConfig` — Auto-detect and explicit-file VAD model settings and their union.
- `SpeechVadSegmentationPolicy`, `SpeechPyannoteSegmentationPolicy` — Policies for VAD and Pyannote-based speech segmentation.
- `SegmentBase`, `SpeechSegmentVadInfo` — Fields shared by segments and optional VAD decision metadata for speech segments.

## Error codes

- Import `SegmentLinkErrorCode` as a type from `react-native-sherpa-onnx/segment` for the corresponding code strings.
- Import `SegmentationErrorCode` as a type from `react-native-sherpa-onnx/segment` for the corresponding code strings.

| Code | Meaning |
| --- | --- |
| `SEGMENT_INVALID_ARGUMENT` | Invalid buffer id, id source, index, or unsupported buffer kind for the called API |
| `SEGMENT_INDEX_OUT_OF_RANGE` | `startIndex` exceeds available segments |
| `SEGMENT_NOT_AVAILABLE` | Segmentation state or required materialization is missing (for example mode is off, or offline text was not segmented yet) |
| `SEGMENT_COMMIT_FAILED` | Manual commit failed due to missing partial/uncommitted content or commit materialization failure |
| `SEGMENT_LINK_INVALID` | Invalid or unsupported link payload (for example invalid `linkType`) |
| `SEGMENT_LINK_MAP_NOT_FOUND` | Link-map handle was released or never existed |
| `SEGMENT_INTERNAL_ERROR` | Native contract failure or unexpected internal state |
| `AUDIO_BUFFER_INVALIDATED` | `attachSegmentationEngine`: the live audio buffer was moved into an offline buffer |
| `SEGMENTATION_BUFFER_NOT_FOUND` | `attachSegmentationEngine`: the live text or live audio buffer is unknown or released |
| `SEGMENTATION_BUFFER_KIND_MISMATCH` | `attachSegmentationEngine`: the id names a buffer of another kind |
| `SEGMENTATION_BUFFER_NOT_RECORDING` | `attachSegmentationEngine`: the live buffer is already finalized |
| `SEGMENTATION_BUFFER_STATE_INVALID` | Offline segmentation (`segmentOfflineBuffer`): the offline buffer is missing or unreadable |
| `SEGMENTATION_ENGINE_ALREADY_ATTACHED` | `attachSegmentationEngine`: an engine is already attached to this buffer |
| `SEGMENTATION_POLICY_INVALID` | Feature-level mode/policy combination is invalid |
| `ENHANCEMENT_INVALID_SEGMENTATION` | Streaming enhancement segmentation config is invalid |
| `SEGMENTATION_ENGINE_DETACHED` | The segmentation engine is not attached (it was not found or was detached). |
| `SEGMENTATION_POLICY_INVALID_FOR_OFFLINE` | The policy evaluator is streaming-only and invalid for offline segmentation. |
| `SEGMENTATION_POLICY_MODEL_UNAVAILABLE` | The model the policy needs is not available. |
| `SEGMENTATION_POLICY_PUNCTUATION_INSTANCE_NOT_FOUND` | The punctuation instance of the policy is unknown. |

**`<MODULE>_OUT_OF_MEMORY` (cross-cutting):** Not emitted by the segmentation APIs themselves, but several **offline** features map native allocation failures to their module code (for example `STT_OUT_OF_MEMORY`, `SEPARATION_OUT_OF_MEMORY`). User-visible reject messages recommend streaming where available **and** point to **this document** (`docs/segmentation-engine.md`) as the guide for chunked offline processing.

Other errors can come from feature engines, buffer modules, or native dependencies. For feature-specific codes, see each feature guide.

## Use case examples

<details>
<summary>Offline-only model on low-memory device: segment first, then run feature per chunk</summary>

```ts
import { segmentOfflineBuffer, getSegments } from 'react-native-sherpa-onnx/segment';

await segmentOfflineBuffer(offlineAudio, {
  evaluator: 'speech_energy_silence',
  silenceThresholdMs: 500,
  minSegmentMs: 1000,
  maxSegmentMs: 30000,
});

const chunks = await getSegments(offlineAudio, 0, 10_000);
for (const chunk of chunks) {
  // Feed each bounded chunk into the offline feature pipeline.
}
```

Use this pattern when one giant offline pass would risk OOM.
</details>

<details>
<summary>Manual live commits for custom UI boundaries</summary>

```ts
import { setPartial, appendPartial, commitSegment } from 'react-native-sherpa-onnx/segment';

await setPartial(liveText, 'first phrase');
await appendPartial(liveText, ' continued');

const committed = await commitSegment(liveText, {
  reason: 'manual_commit',
  source: 'manual',
  meta: { trigger: 'user-tap' },
});

console.log(committed.segmentId);
```

Useful when product UX decides boundaries (button taps, subtitle breaks, custom checkpoints).
</details>

<details>
<summary>Build and query alignment links for subtitle/timing synchronization</summary>

```ts
import {
  createSegmentLinkMap,
  addSegmentLinks,
  getSpeechSegmentsForText,
} from 'react-native-sherpa-onnx/segment';

const linkMap = await createSegmentLinkMap({ textBufferId, audioBufferId });

await addSegmentLinks(linkMap, [
  { textSegmentId: 'txtseg_1', speechSegmentId: 'spseg_4', linkType: 'alignment', confidence: 0.97 },
  { textSegmentId: 'txtseg_2', speechSegmentId: 'spseg_5', linkType: 'alignment', confidence: 0.95 },
]);

const timingCandidates = await getSpeechSegmentsForText(linkMap, 'txtseg_1');
console.log(timingCandidates);
```

This keeps cross-domain mapping explicit and queryable for replay/export flows.
</details>

## Example app


| ![Audio segmentation: audio source buttons, evaluator choice and policy values](./images/example/segmentation_audio_1.png) | ![Audio segmentation: Segment Audio button and a timeline of seven segments](./images/example/segmentation_audio_2.png) | ![Audio segmentation: VAD policy values and a timeline of three segments](./images/example/segmentation_audio_3.png) |
| --- | --- | --- |
| ![Text segmentation: Text tab with input text, evaluator choice and policy](./images/example/segmentation_text_1.png) | ![Text segmentation: Segment Text button and four text segments](./images/example/segmentation_text_2.png) | ![Text segmentation: punctuation instance loaded and four text segments](./images/example/segmentation_text_3.png) |

*Screenshots: the example app's Segmentation Showcase screen (first row: Audio tab; second row: Text tab) — first row, left: the audio source buttons, the evaluator choice and the silence and energy policy values; middle: the Segment Audio button with a timeline of seven segments and their end reasons; right: the VAD model policy values with a timeline of three segments. Second row, left: the Text tab with the input text, the evaluator choice and the policy; middle: the Segment Text button with the four resulting text segments; right: the punctuation instance section with the loaded model, above the same four text segments.*


The monorepo example exposes **Segmentation** (`example/src/screens/segmentation-showcase/SegmentationShowcaseScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#segmentation-showcase).

---

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
