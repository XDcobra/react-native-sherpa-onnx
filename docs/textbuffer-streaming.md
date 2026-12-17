# Pipeline text buffers — live / streaming (`textbuffer`)

## Introduction

**Live native text buffers** for incremental pipelines with partial text, committed segments, and optional spool-backed full history. Use **`onPartial`** for hypothesis streaming and **`onSegment`** for each **committed** text segment without polling (see [Committed text segments](#committed-text-segments-onsegment-no-polling)).

**Import path:** `react-native-sherpa-onnx/textbuffer`

For streaming STT pipelines that write into live text buffers, see [stt-streaming.md](stt-streaming.md).

## Relation to streaming pipelines

Live text buffers are **sinks** or **sources** for segment-oriented workers (STT transcript, streaming punctuation, TTS live overload, …). **Finalizing** a live text buffer (`finalizeLiveTextBuffer`) is a **buffer** operation; **flushing** a running feature is a **pipeline handle** operation on the STT/TTS/punctuation engine — both layers appear in end-to-end flows. See **[Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)**.

---

## Concepts

| Kind | What it is | Typical use |
| --- | --- | --- |
| **[Offline text buffer](textbuffer-offline.md)** | Immutable snapshot for batch readers and metadata slicing. | Offline STT output, alignment input, post-processing. |
| **[Live text buffer](textbuffer-streaming.md)** | Incremental stream (`recording` -> `finished`) with partial window, segment log, optional spool. | Streaming STT/TTS, partial captions, session-local text state. |

Live buffers are **window-first** for low-latency reads.  
When you need full-history guarantees beyond the active window, enable spooling and snapshot with `createOfflineTextBufferFromLive(..., 'fullIfSpooled')`.

---

## Quick start

### Streaming STT -> LiveTextBuffer

```ts
import { createStreamingStt } from 'react-native-sherpa-onnx/stt';
import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  getLiveTextBufferSegmentCount,
  getLiveTextBufferSegments,
  readLiveTextPartial,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

// Track the highest already-printed committed segment index.
let lastSegmentIndex = 0;
const liveAudio = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  channelCount: 1,
});

const liveText = await createEmptyLiveTextBuffer({
  spooling: { mode: 'on' },
  streamEvents: { partial: { enabled: true, minIntervalMs: 0 } },
  // Notify-only partials: pull text when needed (no payload dump on the bridge).
  onPartial: async (event) => {
    // cheap: enough to know a hypothesis changed
    // only when you need the hypothesis text:
    const partial = await readLiveTextPartial(event);
    if (partial.length > 0) console.log('[partial]', partial);
  },
  // Notify-only commits (an STT endpoint commits one) — pull body/meta with readLiveTextSegment.
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`committed #${e.segmentIndex}`, `total=${e.totalSegments}`);

    // A commit is a good checkpoint to pull every segment not printed yet.
    const total = await getLiveTextBufferSegmentCount(liveText);
    if (total <= lastSegmentIndex) return;

    const fresh = await getLiveTextBufferSegments(
      liveText,
      lastSegmentIndex,
      total - lastSegmentIndex
    );
    for (const segment of fresh) {
      console.log(`[segment ${segment.segmentIndex}]`, segment.text);
    }
    lastSegmentIndex = total;
  },
});

const stt = await createStreamingStt({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/my-streaming-model' },
  modelType: 'transducer',
});
const pipeline = await stt.transcribe(liveAudio, liveText, { chunkSize: 3200 });

await startMicToLiveAudioBuffer(liveAudio);
// ... capture ...
await stopMicToLiveAudioBuffer();

await pipeline.flush();

const segmentCount = await getLiveTextBufferSegmentCount(liveText);
const segments = segmentCount > 0 ? await getLiveTextBufferSegments(liveText, 0, segmentCount) : [];
// Final consolidated view after streaming completes.
console.log('[final segments]', segments.map((s) => s.text).join(' '));

await pipeline.stop();
await stt.destroy();
await releasePipelineTextBuffer(liveText);
await releasePipelineAudioBuffer(liveAudio);
```

---

## Committed text segments: `onSegment` (no polling)

Each time the native worker (or `appendLiveTextSegment`) **commits** a new transcript slice, the live text buffer emits **`onSegment`** with a notify-only [`LiveTextBufferSegmentEvent`](../src/textbuffer/types.ts):

- `liveBufferId` — live text buffer id  
- `segmentIndex` / `totalSegments` / `utf16Length` / `source` — enough to know *what* changed  
- Pull body/meta with **`readLiveTextSegment(event)`** or `getLiveTextBufferSegments(..., { includeMeta: true })`

`segmentIndex` strictly increases per live text buffer. Events arrive in commit order even when several writers share a buffer. `totalSegments` is the number of segments retained immediately after that commit. For `appendLiveTextSegment`, the callback may run before or after the append promise resolves.

A listener must not block waiting for another event from the same buffer. A slow listener delays delivery and queues later events.

`meta` on pulled `LiveTextSegment` is a **Fabric-safe JSON tree** (`Record<string, JsonValue>`): scalars, nested objects, and arrays. Soft limits (values beyond these are dropped, not thrown): depth ≤ **4**, array length ≤ **64**, object keys per level ≤ **64**. Non-JSON values are stripped. Public views also remove reserved `__segment*` keys. TTS `meta.extra` remains string-valued only.

This is the right hook when you want **“new subtitle line”** semantics instead of high-frequency **`onPartial`** updates. It complements (does not replace) **`onPartial`** for streaming STT.

```ts
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
} from 'react-native-sherpa-onnx/textbuffer';

const liveText = await createEmptyLiveTextBuffer({
  windowMaxChars: 65536,
  maxSegments: 2048,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`committed #${e.segmentIndex}`, `total=${e.totalSegments}`);

    // only when you need richness:
    const seg = await readLiveTextSegment(e, { includeMeta: true });
    console.log(seg?.text, seg?.meta);
  },
});
```

For attach-after-creation, use **`subscribeLiveTextBufferEvents`** (same shape as `createEmptyLiveTextBuffer` callbacks). See also [Streaming STT](stt-streaming.md#js-events).

---

## API reference

All signatures below are exported from `react-native-sherpa-onnx/textbuffer`.

Ref-first usage is recommended: pass `LiveTextBufferRef` directly.

### Partial events and ordering

Registering `onPartial` enables partial events by default. You can also set `streamEvents.partial.enabled` and `streamEvents.partial.minIntervalMs` when creating the buffer (see [`CreateEmptyLiveTextBufferOptions`](../src/textbuffer/types.ts)).

On Android and iOS, every write to an enabled buffer emits a partial notification, including writes by native components such as the segmentation engine writing a remainder. A segment commit also emits a partial for the updated window, even when the window becomes empty. Use [`onSegment`](#committed-text-segments-onsegment-no-polling) for one notification per committed text segment.

For each buffer, delivered `revision` values increase strictly. Concurrent writes, batching, or a minimum interval can combine multiple updates. When writes stop, the newest revision is always delivered last, even if the last write falls inside the interval. Keep the buffer and subscription alive until that notification arrives. Releasing the buffer cancels pending delivery.

### General

#### `getPipelineTextBufferInfo(buffer)`

```ts
function getPipelineTextBufferInfo(
  buffer: PipelineTextBufferIdSource
): Promise<PipelineTextBufferInfo>;
```

```ts
const info = await getPipelineTextBufferInfo(liveText);
if (info.kind === 'liveTextBuffer') {
  console.log(info.state, info.spool.mode, info.spool.ready, info.spool.bytes);
}
```

#### `releasePipelineTextBuffer(buffer)`

```ts
function releasePipelineTextBuffer(
  buffer: PipelineTextBufferIdSource
): Promise<void>;
```

```ts
await releasePipelineTextBuffer(liveText);
```

Release guarantees:
- live spool handles are closed
- temporary spool files are deleted best-effort
- module teardown releases remaining live buffers and temporary spool files

### Live buffer lifecycle

#### `createEmptyLiveTextBuffer(options?)`

```ts
function createEmptyLiveTextBuffer(
  options?: CreateEmptyLiveTextBufferOptions
): Promise<LiveTextBufferRef>;
```

```ts
const live = await createEmptyLiveTextBuffer({
  spooling: { mode: 'auto', thresholdBytes: 262144 },
  streamEvents: { partial: { enabled: true, minIntervalMs: 0 } },
  onPartial: async (e) => console.log(await readLiveTextPartial(e)),
  onSegment: async (e) =>
    console.log('[commit]', (await readLiveTextSegment(e))?.text),
});
```

Spooling options:
- `mode`: `'off' | 'auto' | 'on'` (default: `'on'`). With `'on'` the journal files are created when the buffer is created, so create can reject with `TEXT_SPOOL_WRITE_FAILED` (or `TEXT_SPOOL_UNAVAILABLE` without a usable path)
- `path`: explicit spool file path
- `temporary`: delete spool on release (default true for auto temp paths)
- `thresholdBytes`: activation threshold for `mode: 'auto'`; the spool starts once the text exceeds it (honoured on Android and iOS)

**Listener cleanup:** `createEmptyLiveTextBuffer` returns a ref with an `unsubscribeEvents` function. Calling `live.unsubscribeEvents()` removes **only** the callbacks passed during this `createEmptyLiveTextBuffer` call.

#### `subscribeLiveTextBufferEvents(liveBuffer, callbacks)`

```ts
function subscribeLiveTextBufferEvents(
  liveBuffer: LiveTextBufferIdSource,
  callbacks: LiveTextBufferCallbacks
): () => void;
```

```ts
const unsub = subscribeLiveTextBufferEvents(live, {
  onPartial: async (e) => console.log(await readLiveTextPartial(e)),
  onSegment: async (e) =>
    console.log((await readLiveTextSegment(e))?.text),
});

// later:
unsub();
```

The live text buffer has no error event: a failure rejects the call that failed, and a pipeline reports it in its `completed` result.

Use this for the **advanced "two-level" event story** (shared with `audiobuffer`):
1. **Default:** Pass callbacks to `createEmptyLiveTextBuffer` and use `live.unsubscribeEvents()`.
2. **Advanced:** Attach additional listeners later (e.g. from a different UI component) using `subscribeLiveTextBufferEvents`. The returned function unregisters **only** the listeners from that specific call.

#### `createLiveTextBufferFromOffline(offlineBuffer)`

```ts
function createLiveTextBufferFromOffline(
  offlineBuffer: OfflineTextBufferIdSource
): Promise<LiveTextBufferRef>;
```

```ts
const liveFromOffline = await createLiveTextBufferFromOffline(offlineSnapshot);
```

#### `finalizeLiveTextBuffer(liveBuffer)`

```ts
function finalizeLiveTextBuffer(
  liveBuffer: LiveTextBufferRecordingSource
): Promise<LiveTextBufferHandleFinished>;
```

```ts
const finished = await finalizeLiveTextBuffer(live);
console.log(finished);
```

### Live buffer readers and segment APIs

#### `getLiveTextBufferPartialSlice(liveBuffer, utf16Start, maxUtf16)`

```ts
function getLiveTextBufferPartialSlice(
  liveBuffer: LiveTextBufferIdSource,
  utf16Start: number,
  maxUtf16: number
): Promise<string>;
```

```ts
const partial = await getLiveTextBufferPartialSlice(live, 0, 256);
```

#### `readLiveTextPartial(event, options?)` / `readLiveTextSegment(event, options?)`

Convenience pull helpers for notify-only events:

```ts
function readLiveTextPartial(
  event: LiveTextBufferPartialEvent,
  options?: { utf16Start?: number; maxUtf16?: number }
): Promise<string>;

function readLiveTextSegment(
  event: LiveTextBufferSegmentEvent,
  options?: {
    includeTokens?: boolean;
    includeTimestamps?: boolean;
    includeMeta?: boolean;
  }
): Promise<LiveTextSegment | undefined>;
```

#### `appendLiveTextSegment(liveBuffer, text, tokens?, timestamps?, meta?)`

```ts
function appendLiveTextSegment(
  liveBuffer: LiveTextBufferRecordingSource,
  text: string,
  tokens?: string[],
  timestampsUs?: number[],
  meta?: Record<string, JsonValue>
): Promise<{ segmentIndex: number }>;
```

`meta` accepts nested JSON (same contract as live `onSegment`); see [Committed text segments](#committed-text-segments-onsegment-no-polling).

```ts
await appendLiveTextSegment(live, 'hello world', ['h', 'e', 'l', 'l', 'o']);
```

#### `getLiveTextBufferSegments(liveBuffer, startIndex, maxCount)`

```ts
function getLiveTextBufferSegments(
  liveBuffer: LiveTextBufferIdSource,
  startIndex: number,
  maxCount: number,
  options?: {
    includeTokens?: boolean;
    includeTimestamps?: boolean;
  }
): Promise<LiveTextSegment[]>;
```

```ts
const segments = await getLiveTextBufferSegments(live, 0, 32);
```

With `includeTimestamps: true` a segment from a streaming STT pipeline carries `timestampsUs` (start of each token) and `startTimeUs` (start of the segment). Token times count from the segment start, because the recognizer restarts at every endpoint; `startTimeUs` is that start on the stream timeline (µs since the first sample fed to the recognizer), so a token sits at `startTimeUs + timestampsUs[i]`:

```ts
const [seg] = await getLiveTextBufferSegments(live, 0, 1, { includeTimestamps: true });
const firstTokenUs = (seg.startTimeUs ?? 0) + (seg.timestampsUs?.[0] ?? 0);
```

`startTimeUs` marks where the recognizer began the segment (after the previous endpoint), not the first word. It is absent for segments added with `appendLiveTextSegment` and for models without token times (e.g. streaming paraformer).

#### `getLiveTextBufferSegmentCount(liveBuffer)`

```ts
function getLiveTextBufferSegmentCount(
  liveBuffer: LiveTextBufferIdSource
): Promise<number>;
```

```ts
const count = await getLiveTextBufferSegmentCount(live);
```

### Conversion: LiveTextBuffer --> OfflineTextBuffer

#### `createOfflineTextBufferFromLive(liveBuffer, mode?)`

```ts
function createOfflineTextBufferFromLive(
  liveBuffer: LiveTextBufferIdSource,
  mode?: OfflineTextBufferFromLiveMode
): Promise<OfflineTextBufferRef>;
```

```ts
const full = await createOfflineTextBufferFromLive(live, 'fullIfSpooled');
```

Strict mode semantics:
- `windowSnapshot`: current in-memory live window
- `fullIfSpooled`: full text from spool only; rejects with `TEXT_SPOOL_*` errors when unavailable (on both platforms, with the native code). A live buffer that never received a write (any `spooling` mode except `off`) has nothing to spool: the result is an empty offline buffer that counts as populated (a later populate rejects with `TEXT_ALREADY_POPULATED`), not an error

## Segmentation

Live text buffers support built-in segmentation configuration through `CreateEmptyLiveTextBufferOptions.segmentation`.

- `off`: no segmentation attachment.
- `manual` (default): boundary management is external.
- `auto`: segmentation engine auto-attaches with text policy (default evaluator: `text_synthetic_auto`).

Use this when streaming text should be segmented at consistent boundaries before downstream consumers (for example streaming TTS) process segments.

```ts
const live = await createEmptyLiveTextBuffer({
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'text_synthetic_auto', sentenceBoundary: true, maxLengthChars: 500 },
  },
  onSegment: async (e) => {
    const seg = await readLiveTextSegment(e);
    console.log('text segment', e.segmentIndex, seg?.text, 'total=', e.totalSegments);
  },
});
```

See [segmentation-engine.md](segmentation-engine.md) for full segmentation semantics and [memory-and-models.md](memory-and-models.md) for memory/OOM context.

---

## Types and constants

```ts
import type {
  LiveTextBufferRef, // live text buffer ref with info + recording handle
  LiveTextBufferInfo, // live buffer metadata including spool status
  LiveTextBufferIdSource, // ref/handle/id accepted by live text APIs
  LiveTextBufferRecordingSource, // recording-only source for append/finalize
  LiveTextSegment, // committed segment shape from live segment log
  LiveTextBufferPartialEvent, // partial event payload for streaming updates
  LiveTextBufferSegmentEvent, // committed-segment event payload (`onSegment`)
  CreateEmptyLiveTextBufferOptions, // options for createEmptyLiveTextBuffer
  OfflineTextBufferFromLiveMode, // conversion mode from live to offline
  PipelineTextBufferInfo, // offline/live metadata union
  PipelineTextErrorCode, // string union of textbuffer error codes
} from 'react-native-sherpa-onnx/textbuffer';

import {
  subscribeLiveTextBufferEvents, // attach additional listeners after buffer creation
  TEXT_DEFAULT_SLICE_COUNT, // default safe slice count for reads
  TEXT_MAX_SLICE_COUNT, // maximum safe slice count for reads
} from 'react-native-sherpa-onnx/textbuffer';
```

### Additional exported types

- `LiveTextBufferHandleRecording`, `LiveTextBufferHandle` — Handle of a recording buffer and the union of recording and finished handles.
- `LiveTextBufferState`, `LiveTextBufferPartialSource` — Live buffer state and origin of a partial text segment.
- `TextBufferSpoolingMode`, `TextBufferSpoolingOptions`, `LiveTextBufferSpoolInfo` — Spooling mode, configuration, and reported spool status.
- `TextSegmentationMode`, `TextSegmentationConfig` — Mode and configuration for text segmentation.
- `StreamEventSpec` — Enables an event stream and sets its minimum notification interval in milliseconds.

## Error codes

- Import `PipelineTextErrorCode` as a type from `react-native-sherpa-onnx/textbuffer` for the corresponding code strings.

The following codes are the relevant runtime outcomes for live/streaming text-buffer operations in this document (`create`, `append`, `finalize`, `slice`, `createOfflineTextBufferFromLive`, `release`).

| Code | Meaning |
| --- | --- |
| `TEXT_BUFFER_NOT_FOUND` | Referenced text buffer id does not exist |
| `TEXT_BUFFER_KIND_MISMATCH` | Buffer kind does not match called API (offline vs live) |
| `TEXT_INVALID_ARGUMENT` | Invalid argument or malformed buffer id; also an unknown `spooling.mode` at create or an unknown snapshot mode |
| `TEXT_INVALID_STATE` | Operation is not allowed in the current buffer state |
| `TEXT_ALREADY_FINALIZED` | Operation requires `recording` buffer but live buffer is already finished (write, append, append segment, finalize) |
| `TEXT_SLICE_INVALID` | Live partial/segment slice range is invalid |
| `TEXT_SLICE_TOO_LARGE` | Requested live slice exceeds native safety limits |
| `TEXT_SPOOL_UNAVAILABLE` | Spool-required operation requested but spool is disabled/unavailable |
| `TEXT_SPOOL_WRITE_FAILED` | Writing to live text spool failed |
| `TEXT_SPOOL_READ_FAILED` | Reading live text spool failed |
| `TEXT_SPOOL_CORRUPTED` | Spool content is corrupted or inconsistent |
| `TEXT_INTERNAL_ERROR` | Generic native text buffer failure |

---

## See also

- [Pipeline text buffers — offline](textbuffer-offline.md)
- [Streaming STT](stt-streaming.md)
- [Pipeline audio buffers — live / streaming](audiobuffer-streaming.md)

## Use case examples

<details>
<summary>Event-driven partial rendering with commit-triggered segment reads</summary>

```ts
let last = 0;
const liveText = await createEmptyLiveTextBuffer({
  streamEvents: { partial: { enabled: true, minIntervalMs: 0 } },
  onPartial: async (event) => {
    console.log('[partial]', await readLiveTextPartial(event));
  },
  onSegment: async () => {
    const total = await getLiveTextBufferSegmentCount(liveText);
    if (total <= last) return;
    const fresh = await getLiveTextBufferSegments(liveText, last, total - last);
    fresh.forEach((s) => console.log('[segment]', s.text));
    last = total;
  },
});
```

</details>

<details>
<summary>Convert finished live session to strict full-history offline snapshot</summary>

```ts
await finalizeLiveTextBuffer(liveText);
const offline = await createOfflineTextBufferFromLive(liveText, 'fullIfSpooled');
const info = await getPipelineTextBufferInfo(offline);
const text = await getOfflineTextBufferTextSlice(offline, 0, info.utf16Length);
console.log(text);
await releasePipelineTextBuffer(offline);
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
