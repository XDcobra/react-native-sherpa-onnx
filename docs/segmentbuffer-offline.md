# Pipeline segment buffers — offline (`segmentbuffer`)

## Introduction

**Offline segment buffers** are immutable segment snapshots used by batch consumers, export, and deterministic replay.

**Import path:** `react-native-sherpa-onnx/segmentbuffer`

For live append/event flows, see [segmentbuffer-streaming.md](segmentbuffer-streaming.md).

---

## Concepts

| Kind | What it is | Typical use |
| --- | --- | --- |
| **[Offline segment buffer](segmentbuffer-offline.md)** | Immutable segment list (`state: immutable`). | Batch readers, export, deterministic post-processing. |
| **[Live segment buffer](segmentbuffer-streaming.md)** | Incremental segment stream (`recording -> finished`) with optional spool. | Streaming VAD / alignment and runtime UI updates. |

Offline buffers can be created:
- empty via `createEmptyOfflineSegmentBuffer(...)`
- from live via `createOfflineSegmentBufferFromLive(...)`

Conversion mode:
- `windowSnapshot`: current in-memory live window
- `fullIfSpooled`: strict full-history conversion; requires available spool

Native segment JSON decodes Unicode escapes in IDs and labels, including supplementary characters such as emoji. When reading a segment list, the payload retains its original JSON representation.

---

## Main API (summary)

### General

- `getPipelineSegmentBufferInfo`
- `releasePipelineSegmentBuffer`

### Offline buffer

- `createEmptyOfflineSegmentBuffer`
- `createOfflineSegmentBufferFromLive`
- `getOfflineSegmentBufferSegments`

Types: see [`src/segmentbuffer/types.ts`](../src/segmentbuffer/types.ts). Buffer arguments use matching `*IdSource` unions (ref, branded handle, or raw id string). `sourceAudioBufferId` supports `PipelineAudioBufferIdSource` (for example audio buffer ref or id).

---

## Quick start

```ts
import {
  createEmptyOfflineSegmentBuffer,
  createOfflineSegmentBufferFromLive,
  getOfflineSegmentBufferSegments,
  getPipelineSegmentBufferInfo,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

// 1) Create empty offline segment buffer (optional source audio association).
const offline = await createEmptyOfflineSegmentBuffer();

// 2) Or snapshot a live segment stream to immutable offline buffer.
const snapshot = await createOfflineSegmentBufferFromLive(liveSegments, 'fullIfSpooled');

// 3) Read segment window and inspect metadata.
const segments = await getOfflineSegmentBufferSegments(snapshot, 0, 64);
const info = await getPipelineSegmentBufferInfo(snapshot);
console.log(info.kind, info.segmentCount, segments.length);

await releasePipelineSegmentBuffer(snapshot);
await releasePipelineSegmentBuffer(offline);
```

---

## API reference

### General

#### `getPipelineSegmentBufferInfo(buffer)`

```ts
function getPipelineSegmentBufferInfo(
  buffer: PipelineSegmentBufferIdSource
): Promise<PipelineSegmentBufferInfo>;
```

```ts
const info = await getPipelineSegmentBufferInfo(offline);
console.log(info.kind, info.state);
```

#### `releasePipelineSegmentBuffer(buffer)`

```ts
function releasePipelineSegmentBuffer(
  buffer: PipelineSegmentBufferIdSource
): Promise<void>;
```

```ts
await releasePipelineSegmentBuffer(offline);
```

### Offline buffer

#### `createEmptyOfflineSegmentBuffer(options?)`

```ts
function createEmptyOfflineSegmentBuffer(
  options?: CreateEmptyOfflineSegmentBufferOptions
): Promise<OfflineSegmentBufferRef>;
```

```ts
const offline = await createEmptyOfflineSegmentBuffer({
  sourceAudioBufferId: liveAudioRef, // or: 'live_<uuid>'
});
```

#### `createOfflineSegmentBufferFromLive(liveBuffer, mode?)`

```ts
function createOfflineSegmentBufferFromLive(
  liveBuffer: LiveSegmentBufferIdSource,
  mode?: OfflineSegmentBufferFromLiveMode
): Promise<OfflineSegmentBufferRef>;
```

```ts
const offline = await createOfflineSegmentBufferFromLive(liveSegments, 'fullIfSpooled');
```

#### `fillOfflineSegmentBufferFromLive(target, live, mode?)`

```ts
function fillOfflineSegmentBufferFromLive(
  target: OfflineSegmentBufferIdSource,
  live: LiveSegmentBufferIdSource,
  mode?: OfflineSegmentBufferFromLiveMode
): Promise<void>;
```

```ts
await finalizeLiveSegmentBuffer(live);
await fillOfflineSegmentBufferFromLive(target, live);
```

Copies a live snapshot into an existing empty offline buffer while preserving its ID. A previously filled target is left intact, including a target filled from an empty snapshot. The default `'fullIfSpooled'` requires a readable spool. Use `'windowSnapshot'` for the current retained window. Await the fill before a downstream reader uses the target. Use one writer per target.

#### `getOfflineSegmentBufferSegments(buffer, start?, maxCount?)`

```ts
function getOfflineSegmentBufferSegments(
  buffer: OfflineSegmentBufferIdSource,
  start?: number,
  maxCount?: number
): Promise<SegmentMeta[]>;
```

```ts
const segments = await getOfflineSegmentBufferSegments(offline, 0, 64);
console.log(segments.map((s) => s.durationUs));
```

Returned segment payloads are kind-discriminated. Nested arrays and explicit null values are
preserved on both platforms.

- `kind: 'speech'` -> strict `SpeechSegmentPayload` subtype by `payload.source`:
  - `source: 'vad'` -> `source`, `engine`, `decision`, `score`
  - `source: 'stt'` -> `source`, `transcript`, `tokenCount`, `isFinal`
  - `source: 'tts'` -> `source`, `text`, `chunkIndex`, `isFinalChunk`
  - `source: 'sid'` -> `source`, `speakerName` (`string | null`)
  - `source: 'pyannote'` -> `source` only (union speech spans from `speech_pyannote_segmentation`)
  - `source: 'languageId'` -> `source`, `lang` (optional `confidence`)
  - `source: 'audioTagging'` -> `source`, optional `primaryName`, optional `events` (`{ name, index, prob }[]`)
- `kind: 'alignment'` -> strict `AlignmentSegmentPayload` (`text`, `timingMode`, `granularity`, ...)

```ts
for (const seg of segments) {
  if (seg.kind === 'alignment') {
    console.log(seg.payload?.text, seg.payload?.granularity);
  } else {
    console.log(seg.payload);
  }
}
```

---

## Types and constants

```ts
import type {
  OfflineSegmentBufferRef, // immutable offline segment buffer ref
  OfflineSegmentBufferInfo, // offline segment buffer metadata
  OfflineSegmentBufferIdSource, // ref/handle/id accepted by offline APIs
  OfflineSegmentBufferFromLiveMode, // conversion mode from live to offline
  SegmentMeta, // returned segment metadata union (speech/alignment/diarization)
  SpeechSegmentMeta, // speech segment metadata subtype
  AlignmentSegmentMeta, // alignment segment metadata subtype
  SpeechSegmentPayload, // strict payload contract for speech segments
  AlignmentSegmentPayload, // strict payload contract for alignment segments
  PipelineSegmentBufferInfo, // offline/live metadata union
  PipelineSegmentErrorCode, // string union of segmentbuffer error codes
} from 'react-native-sherpa-onnx/segmentbuffer';
```

### Additional exported types

- `AlignmentSegmentMeta`, `SpeechSegmentMeta`, `DiarizationSegmentMeta` — Committed segment metadata variants distinguished by `kind`.
- `DiarizationSegmentPayload`, `DiarizationSegmentInput` — Payload for a diarization segment and the input for appending one.
- `SpeechSegmentPayloadSource` — Discriminates speech payloads by the producer of the segment.
- `SpeakerIdentificationSpeechSegmentPayload`, `PyannoteSpeechSegmentPayload`, `VadSpeechSegmentPayload` — Speech payloads emitted by speaker identification, Pyannote segmentation, and VAD.
- `SegmentKind` — The speech, alignment, or diarization discriminator.
- `OfflineSegmentBufferState`, `OfflineSegmentBufferHandle` — State and typed handle of an offline segment buffer.

## Error codes

- Import `PipelineSegmentErrorCode` as a type from `react-native-sherpa-onnx/segmentbuffer` for the corresponding code strings.
- Import `SegmentLinkErrorCode` as a type from `react-native-sherpa-onnx/segment` for the corresponding code strings.

The following codes are the relevant runtime outcomes for offline reads and live-to-offline conversion in this page.

| Code | Meaning |
| --- | --- |
| `SEGMENT_BUFFER_NOT_FOUND` | Referenced segment buffer does not exist |
| `SEGMENT_BUFFER_KIND_MISMATCH` | Buffer kind does not match called API |
| `SEGMENT_INVALID_ARGUMENT` | Invalid argument or malformed id |
| `SEGMENT_INVALID_STATE` | Operation not allowed in current state |
| `SEGMENT_ALREADY_FINALIZED` | Recording-only operation used on finished live buffer |
| `SEGMENT_SLICE_INVALID` | Invalid slice range |
| `SEGMENT_SPOOL_UNAVAILABLE` | `fullIfSpooled` requested but spool unavailable |
| `SEGMENT_SPOOL_WRITE_FAILED` | Spool write failed in prior live stage |
| `SEGMENT_SPOOL_READ_FAILED` | Spool read failed |
| `SEGMENT_SPOOL_CORRUPTED` | Spool content is corrupted |
| `SEGMENT_INTERNAL_ERROR` | Generic native failure |
| `SEGMENT_COMMIT_FAILED` | There is no partial text to commit. |
| `SEGMENT_INDEX_OUT_OF_RANGE` | `startIndex` is outside the segment count. |
| `SEGMENT_INVALID` | A segment is malformed (empty id, unknown domain or invalid reason). |
| `SEGMENT_LINK_INTERNAL_ERROR` | An unexpected native failure of the link map. |
| `SEGMENT_LINK_INVALID` | A link map or one of its links is malformed. |
| `SEGMENT_LINK_MAP_NOT_FOUND` | The link map id is unknown. |
| `SEGMENT_NOT_AVAILABLE` | Segmentation is disabled for this live audio buffer. |

---

## See also

- [Pipeline segment buffers — live / streaming](segmentbuffer-streaming.md)
- [Voice Activity Detection (streaming)](vad-streaming.md)

## Use case examples

<details>
<summary>Persist finalized live VAD segments for deterministic replay</summary>

```ts
await finalizeLiveSegmentBuffer(liveSegments);
const offline = await createOfflineSegmentBufferFromLive(liveSegments, 'fullIfSpooled');
const segments = await getOfflineSegmentBufferSegments(offline, 0, 256);
console.log(segments.length);
await releasePipelineSegmentBuffer(offline);
```

</details>

<details>
<summary>Read only alignment segments from an offline segment snapshot</summary>

```ts
const items = await getOfflineSegmentBufferSegments(offlineSegments, 0, 512);
const alignmentOnly = items.filter((s) => s.kind === 'alignment');
alignmentOnly.forEach((seg) => console.log(seg.payload?.text, seg.payload?.timingMode));
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
