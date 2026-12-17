# Pipeline audio buffers — live / streaming (`audiobuffer`)

## Introduction

**Live** native audio buffers: rolling window, optional spool, mic and **append** producers, and hooks used by **streaming** STT, enhancement pipelines, and waveform UI.

**Import path:** `react-native-sherpa-onnx/audiobuffer`

For decode helpers (FFmpeg, WAV conversion), see `react-native-sherpa-onnx/audio` and [audio-conversion.md](audio-conversion.md). For immutable offline workflows, see [Pipeline audio buffers — offline](audiobuffer-offline.md).

Practical default policy: live buffers default to `16000` Hz, so VAD/STT/segmentation typically consume `16000` PCM unless you explicitly configure another rate.

## Relation to streaming pipelines

Live audio buffers are the usual **operand** for native workers (STT, enhancement, VAD, …). Those features return a **pipeline handle** (`stop` / `flush` / `reset` / `getStatus` / `completed`) that coordinates the worker with **mic stop**, **`finalizeLiveAudioBuffer`**, and teardown — separate from the buffer APIs on this page. See **[Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)**.

---

## Concepts

| Kind | What it is | Typical use |
| --- | --- | --- |
| **[Offline buffer](audiobuffer-offline.md)** | One-shot, **immutable** clip: full PCM decoded on the native side (small clips in memory, large WAVs often **file-backed**). | Batch STT/TTS/alignment, preparing a file once, then feeding it into APIs via a **buffer ref/id** (prefer refs) instead of a huge float array in JS. |
| **[Live buffer](audiobuffer-streaming.md)** | **Rolling** window (ring) plus optional **spool** for long sessions; lifecycle **`recording` → `finished`**. Mic, file replay, and native pipeline workers all **append** on the native side. | Mic capture, streaming STT/enhancement, waveform UI, any stage that must grow over time while another native consumer **drains** the same buffer. |

**Offline and live work together:** both use **stable buffer ids** and the same TurboModule surface. Use **`appendOfflineToLiveAudioBuffer`** to play an offline clip into a live stream, **`ingestFileToLiveAudioBuffer`** to decode a file directly into a recording buffer, and **`createOfflineAudioBufferFromLive`** (on the [offline](audiobuffer-offline.md) page) to convert live audio for batch work. The default `fullIfSpooled` **moves** the recording (the live handle is invalid afterwards); `windowSnapshot` copies the ring and keeps the live buffer. Native pipelines chain **live → live** so PCM **stays in native memory** between stages.

**Why this is fast:** orchestration uses **ids and small control calls**; steady-state streaming does not push PCM through the JS bridge. JS receives **events** (e.g. `pipelineLiveAudioChunk` / `onFramesAppended` for PCM, **`onSegment`** when live speech segmentation commits a slice, …) with metadata: **`appendKind`** (`ingress` | `pipeline` | `mixed`) plus **`ingressSource`** or **`pipelineWriter`** when applicable.

`pipelineLiveAudioChunk` means: **new frames were appended to the live buffer** — one contract for waveform UI, logging, and streaming STT without tying those concerns to a specific producer.

---

## `info` lifecycle (live buffers)

`LiveAudioBufferRef.info` is **not** a live view of native state.

| When | What `info` means |
| --- | --- |
| **`createEmptyLiveAudioBuffer`** | Snapshot at creation (`state: 'recording'`, usually `durationUs: 0`). |
| **While recording** | Stale unless you call `refreshLiveAudioBufferInfo` / `refreshLiveAudioBufferRef`. For timers and meters, prefer **`onFramesAppended`** → `totalSamplesWritten` (and `sampleRate`). |
| **`finalizeLiveAudioBuffer`** | Returns **`LiveAudioBufferFinishedRef`** with **fresh** `info` (`state: 'finished'`, full-session `durationUs` / `numSamples`). Use this — not the recording ref’s cached `info`. |
| **Any time** | `getPipelineAudioBufferInfo` or `refreshLiveAudioBufferInfo` re-query native metadata. |

While `state === 'recording'`, `info.numSamples` reflects the **ring window** (`min(totalSamplesWritten, windowCapacity)`), not always total session length.

---

## Live buffer callbacks: `onFramesAppended` vs `onSegment`

Both are **optional**, **push-based** callbacks on `createEmptyLiveAudioBuffer` (or `subscribeLiveAudioBufferEvents`). They answer different questions:

| Callback | Fires when | Typical use |
| --- | --- | --- |
| **`onFramesAppended`** | New **PCM samples** were appended to the ring (ingress: mic, JS `append*`, offline append, `file_ingest`; or pipeline output: enhancement, TTS, separation). | Waveform / levels, ingress throughput, pipeline output progress. |
| **`onSegment`** | A **speech segment** was **committed** on this live audio buffer (segmentation log updated). | “A new speech slice exists” without polling; drive UI that cares about **segment boundaries**, not raw frame rate. |

**`onSegment` payload (`LiveAudioBufferSegmentEvent`) — notify + pull:**

Live speech commits are **notify + pull** (same contract as live segment buffers). Timing/routing scalars come on the event; embedded `SpeechSegment` / `payload` do **not**.

- `liveBufferId` — live audio buffer id
- `segmentBufferId` — associated live segment buffer (for `readLiveSegment`)
- `segmentId` / `segmentIndex` / `totalSegments`
- `startSample` / `endSample` / `sampleRate` / `durationUs` / optional `confidence`
- optional annotation scalars: `reason` / `source` / `createdAtMs`

Map to a domain [`SpeechSegment`](../src/segment/segment.ts) with **`liveAudioNotifyToSpeechSegment(event)`**. Pull `SegmentMeta` (including `payload`) with segmentbuffer **`getLiveSegmentBufferSegments(segmentBufferId, segmentIndex, 1)`** (or `readLiveSegment` when you already have a segment-buffer notify). **No PCM** on the event — read samples with `getLiveAudioBufferSamplesSlice` if needed. Canonical segment detail: [segmentbuffer-streaming — Committed segments](segmentbuffer-streaming.md#committed-segments-onsegmentappended-notify--pull).

```ts
import {
  createEmptyLiveAudioBuffer,
  liveAudioNotifyToSpeechSegment,
} from 'react-native-sherpa-onnx/audiobuffer';
import { getLiveSegmentBufferSegments } from 'react-native-sherpa-onnx/segmentbuffer';

const live = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  segmentation: { mode: 'auto', policy: { evaluator: 'speech_energy_silence' } },
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`#${e.segmentIndex}`, e.startSample, e.endSample, `${e.durationUs / 1000} ms`);

    // product SpeechSegment from notify scalars (no pull):
    const speech = liveAudioNotifyToSpeechSegment(e);

    // only when you need SegmentMeta richness (payload):
    const [meta] = await getLiveSegmentBufferSegments(
      e.segmentBufferId,
      e.segmentIndex,
      1
    );
    console.log(speech.segmentId, meta?.payload);
  },
});
```

**Requirements:** `onSegment` is only meaningful when **live audio segmentation** is active — set `segmentation.mode` to `'auto'` (policy-driven) or `'manual'` (you or native code commits segments). With `segmentation.mode === 'off'` (default), there are **no** speech segment commits, so **`onSegment` will not fire**. See [Segmentation engine](segmentation-engine.md) for policy evaluators.

**Streaming STT transcript segments** live on the **`LiveTextBuffer`**, not on the live audio buffer: use **`createEmptyLiveTextBuffer({ onSegment })`** or `subscribeLiveTextBufferEvents` — see [Pipeline text buffers — live / committed segments](textbuffer-streaming.md#committed-text-segments-onsegment-no-polling).

**Advanced:** attach extra listeners after creation with `subscribeLiveAudioBufferEvents(live, { onSegment, ... })`; the unsub function removes only that subscription.

Types: [`CreateEmptyLiveAudioBufferOptions`](../src/audiobuffer/types.ts), [`LiveAudioBufferSegmentEvent`](../src/audiobuffer/types.ts).

---

## Errors

- Import `DecodeErrorCode` as a type from `react-native-sherpa-onnx/audiobuffer` for the corresponding code strings.
- Import `PipelineAudioErrorCode` as a type from `react-native-sherpa-onnx/audiobuffer` for the corresponding code strings.

Asynchronous functions reject with an `Error` that has a `code` string property. The synchronous sample functions (`appendSamplesToLiveAudioBuffer`, `getLiveAudioBufferSamplesSlice`) throw an `Error` with the same `code` and a message of the form `CODE: message`. The codes are listed in [Error codes](audiobuffer-offline.md#error-codes).

---

## Permissions

- **Android:** `RECORD_AUDIO`
- **iOS:** `NSMicrophoneUsageDescription`

---

## Ring window vs spool persistence

Live buffers are **window-first streaming buffers**:

- the active ring window is the primary read source for streaming consumers
- old frames are dropped from active reads once they leave the window
- no hidden full-history replay is implied by default behavior

`ringMs` (default 60 000, at least one second) sizes the ring in RAM. `retention` decides what a spool on disk keeps behind it:

| `retention` | Spool |
| --- | --- |
| omitted / `'auto'` | Keeps the whole session. The SDK deletes its temporary file on release. |
| `'session'` | Keeps the whole session with the same spool policy as `'auto'`. |
| `'none'` | No spool: reads and drains see the ring only, so a consumer that lags more than `ringMs` loses audio. |
| `{ mode: 'maxDuration', maxMs, path? }` | Keeps at least the newest `maxMs` (a finite number > 0). Older samples are deleted once a quarter of the cap more has piled up, so the spool holds between `maxMs` and 1.25 × `maxMs`. |
| `{ mode: 'path', path, trim? }` | Your file at `path`, kept after release. `trim: { maxMs }` caps it like `maxDuration`; `'auto'` / `'session'` keep the whole session. |

Use `trim` only with `mode: 'path'` and top-level `maxMs` only with `mode: 'maxDuration'`.

```ts
const live = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  ringMs: 10_000,
  retention: { mode: 'maxDuration', maxMs: 120_000 },
});
```

A caller-supplied spool path is kept after release on both platforms. This also applies when
the native create options supply a path in `'auto'` or `'session'` mode. An offline buffer
made from the spool (`fullIfSpooled`, `transferOfflineAudioBufferFromLive`) may map it in
place. Do not truncate or overwrite it in place while such a buffer lives. Deleting, moving,
renaming or replacing it is fine, and recording to the same path again through the SDK is safe
(see "Your spool file stays yours" in [audiobuffer-offline.md](audiobuffer-offline.md)).
Use a path in the app's own storage with default file protection.

A spool is what full-history APIs read: `createOfflineAudioBufferFromLive({ mode: 'fullIfSpooled' })`, `transferOfflineAudioBufferFromLive` (both move the recording), saving or visualizing a finished buffer, and native consumers that fall behind the ring. With a cap, they get the kept tail: it ends at the newest sample, and `totalSamplesWritten` still counts the whole session. A native consumer behind the kept samples goes on from the oldest one kept. A cap that is not a finite number > 0 rejects with `AUDIO_INVALID_ARGUMENT`.

A spool that was asked for (`'auto'`, `'session'`, `maxDuration` or `path`) whose file cannot be created or whose WAV header cannot be written (bad path, no permission, no space left) rejects the creation with `AUDIO_SPOOL_UNAVAILABLE`; the buffer does not start without it. Only `retention: 'none'` has no spool, and only its moves and transfers copy the ring.

A write to the spool can still fail while recording (the storage fills up, the file goes away). The recording then goes on in the ring, the spool stops at its last good sample and `info.spoolFailed` turns `true` (read it with `refreshLiveAudioBufferInfo`; `finalizeLiveAudioBuffer` returns it fresh). The file no longer holds the whole session, so `fullIfSpooled` conversions, `transferOfflineAudioBufferFromLive`, saving the finished buffer (`saveAudioAsFile`) and visualizing it reject with `AUDIO_TRANSFER_SPOOL_UNAVAILABLE` and leave the live buffer valid; `windowSnapshot` still copies the ring. The SDK seals the WAV header with the last good sample count, so a spool file at your own `path` is a valid WAV of what was written. A native consumer that fell behind the ring when the spool failed gets `AUDIO_CURSOR_LAG_EXCEEDED`.

---

## Quick start

### Live mic + streaming STT (pipeline path)

```typescript
// Mic → live ring buffer → native streaming STT worker → live text buffer.
// Text updates are **event-driven**: `onPartial` streams hypotheses, `onSegment` fires on each commit — no `setInterval` poll loop.
// PCM ingress still uses `onFramesAppended` on the live audio buffer.

import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { createStreamingStt } from 'react-native-sherpa-onnx/stt';
import {
  createEmptyLiveTextBuffer,
  getLiveTextBufferSegmentCount,
  getLiveTextBufferSegments,
  readLiveTextPartial,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import {
  listAvailableInputDevices,
  listAvailableOutputDevices,
  setPipelineAudioRoutePreference,
} from 'react-native-sherpa-onnx/audio';

const SAMPLE_RATE = 16000;

// Online recognizer + text sink (same sample rate as `live` below).
const recognizer = await createStreamingStt({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/my-streaming-model' },
  modelType: 'transducer',
});
const textOut = await createEmptyLiveTextBuffer({
  windowMaxChars: 65536,
  maxSegments: 2048,
  streamEvents: { partial: { enabled: true, minIntervalMs: 0 } },
  onPartial: async (event) => {
    // cheap: enough to know a hypothesis changed (an endpoint commits a segment: onSegment)
    // only when you need the hypothesis text:
    const partial = await readLiveTextPartial(event);
    if (partial.length > 0) {
      console.log('[partial]', partial);
      // Example output: [partial] hello wor
    }
  },
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`committed #${e.segmentIndex}`, `total=${e.totalSegments}`);
    // only when you need richness (transcript body):
    const seg = await readLiveTextSegment(e);
    console.log(seg?.text);
    // Example output: hello world
  },
});

// Live audio: mic and/or append paths show up as `onFramesAppended` with appendKind + ingressSource.
const live = await createEmptyLiveAudioBuffer({
  sampleRate: SAMPLE_RATE,
  channelCount: 1,
  ringMs: 120_000,
  streamEvents: { framesAppended: { enabled: true, minIntervalMs: 0 } },
  onFramesAppended: (e) => {
    // cheap: enough for meters / progress (no PCM on the bridge)
    if (e.appendKind === 'ingress') {
      console.log(`[${e.ingressSource}] +${e.frameCount} frames`);
      // Example output: [mic] +320 frames
    }
  },
  onError: (e) => {
    // Android: the mic failed while capturing. iOS sends none (a failed mic start rejects).
    console.error('Live buffer error:', e.message, e.liveBufferId);
  },
});

// Starts native worker: drains `live`, writes partial + segments to `textOut`.
const pipeline = await recognizer.transcribe(live, textOut, {
  chunkSize: 3200,
});

// Optional: set global input/output preference before starting mic.
// See: [Pipeline Audio Session Coordination](audio-session.md)
const inputDevices = await listAvailableInputDevices();
const outputDevices = await listAvailableOutputDevices();
const preferredInput = inputDevices.find((d) => d.kind === 'built_in_mic') ?? inputDevices[0];
const preferredOutput =
  outputDevices.find((d) => d.kind === 'built_in_speaker') ?? outputDevices[0];

await setPipelineAudioRoutePreference({
  ...(preferredInput ? { inputDeviceId: preferredInput.id } : {}),
  ...(preferredOutput ? { outputDeviceId: preferredOutput.id } : {}),
});

await startMicToLiveAudioBuffer(live);
// … recording …
await stopMicToLiveAudioBuffer();

await pipeline.flush();

// Optional one-shot pull after `flush()` if you want a final joined string
// (not required if you already handled every line in `onSegment`).
const segmentCount = await getLiveTextBufferSegmentCount(textOut);
const segments =
  segmentCount > 0 ? await getLiveTextBufferSegments(textOut, 0, segmentCount) : [];
console.log('[final joined]', segments.map((s) => s.text).join(' '));

live.unsubscribeEvents();
textOut.unsubscribeEvents();
await pipeline.stop();
await recognizer.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(live);
```

`onFramesAppended` receives producer metadata only: `appendKind`, optional `ingressSource` / `pipelineWriter`, `frameCount`, `sampleRate`, `totalSamplesWritten`. When `appendKind === 'mixed'`, event throttling coalesced different producers in one window. On the text sink, opt in to **`streamEvents.partial`** (or pass **`onPartial`** alone — it opts in) and **`onSegment`** for push-driven UI; see [Pipeline text buffers — live](textbuffer-streaming.md).

Android microphone appends count the frames each append wrote at the buffer's sample rate, including frames written before a partial append ended. Concurrent producers contribute their own frames to the event count.

---

## Example: producer-agnostic callback with mixed ingress sources

```typescript
// No microphone: push a tiny float chunk, then splice a whole offline WAV into the same live buffer.
// Same `onFramesAppended` callback sees different ingressSource values (`append` vs `append_offline`).

import {
  createEmptyLiveAudioBuffer,
  appendSamplesToLiveAudioBuffer,
  appendOfflineToLiveAudioBuffer,
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

const offline = await createOfflineAudioBufferFromFile({
  kind: 'fs',
  path: '/tmp/voice.wav',
});

const live = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  streamEvents: { framesAppended: { enabled: true, minIntervalMs: 50 } },
  onFramesAppended: (e) => {
    if (e.appendKind === 'ingress') {
      console.log(
        `[${e.ingressSource}] +${e.frameCount} frames, total=${e.totalSamplesWritten}`
      );
      // Example output: [append] +3 frames, total=3
      // Example output: [append_offline] +48000 frames, total=48003
    }
  },
});

appendSamplesToLiveAudioBuffer(live, new Float32Array([0.1, 0.2, 0.3]), 16000); // ingressSource=append
await appendOfflineToLiveAudioBuffer(live, offline); // ingressSource=append_offline

live.unsubscribeEvents();
await releasePipelineAudioBuffer(offline);
await releasePipelineAudioBuffer(live);
```

---

## Main API (summary)

### General

- `getPipelineAudioBufferInfo`, `refreshLiveAudioBufferInfo`, `refreshLiveAudioBufferRef`, `releasePipelineAudioBuffer`

### Live buffer

- `createEmptyLiveAudioBuffer`, `subscribeLiveAudioBufferEvents`
- `startMicToLiveAudioBuffer`, `pauseMicToLiveAudioBuffer`, `resumeMicToLiveAudioBuffer`, `getMicCaptureState`, `stopMicToLiveAudioBuffer`
- `appendSamplesToLiveAudioBuffer`, `appendOfflineToLiveAudioBuffer`, `ingestFileToLiveAudioBuffer`, `finalizeLiveAudioBuffer` (returns `LiveAudioBufferFinishedRef`)
- `getLiveAudioBufferSamplesSlice`
- `installJsi`, `isJsiAvailable`
- Callbacks: `onFramesAppended` / **`onSegment`** / `onError` / `onMicInputChanged` / `onMicPaused` / `onMicResumed` / `onMicInterruptionEnded` on `createEmptyLiveAudioBuffer`, or `subscribeLiveAudioBufferEvents` (see [Live buffer callbacks](#live-buffer-callbacks-onframesappended-vs-onsegment))
- High-frequency native → JS for appends: optional `streamEvents.framesAppended` (`enabled` + `minIntervalMs`); if omitted, registering `onFramesAppended` opts in to events (see [`CreateEmptyLiveAudioBufferOptions`](../src/audiobuffer/types.ts))

Device routing belongs to `react-native-sherpa-onnx/audio`: use `listAvailableInputDevices()`, `listAvailableOutputDevices()`, and `setPipelineAudioRoutePreference(...)`.

Types: see [`src/audiobuffer/types.ts`](../src/audiobuffer/types.ts). **`createEmptyLiveAudioBuffer`** returns **`LiveAudioBufferRef`** (`info` snapshot + `LiveBufferHandleRecording` + `unsubscribeEvents`). **`finalizeLiveAudioBuffer`** returns **`LiveAudioBufferFinishedRef`** (`bufferId` + authoritative `info`). Buffer parameters use **`LiveAudioBufferIdSource`**, **`LiveAudioBufferRecordingSource`**, or **`PipelineAudioBufferIdSource`**: pass the ref, last **`PipelineAudioBufferInfo`**, a branded handle, or a raw string id. See [`info` lifecycle](#info-lifecycle-live-buffers).

---

## API reference

All signatures below are exported from `react-native-sherpa-onnx/audiobuffer`. Unless noted, buffer arguments accept the matching `*IdSource` union (ref, info snapshot, handle, or string). Device/route APIs are exported from `react-native-sherpa-onnx/audio`.

Ref-first usage is recommended: pass the buffer ref directly. Raw string ids are optional; malformed ids are rejected early with `AUDIO_INVALID_ARGUMENT`.

### General

#### `getPipelineAudioBufferInfo(buffer)`

```ts
function getPipelineAudioBufferInfo(
  buffer: PipelineAudioBufferIdSource
): Promise<PipelineAudioBufferInfo>;
```

```ts
const info = await getPipelineAudioBufferInfo(live);
console.log(info.kind, info.state);
```

#### `refreshLiveAudioBufferInfo(source)` / `refreshLiveAudioBufferRef(ref)`

```ts
function refreshLiveAudioBufferInfo(
  source: LiveAudioBufferIdSource
): Promise<LiveAudioBufferInfo>;

function refreshLiveAudioBufferRef(ref: LiveAudioBufferRef): Promise<LiveAudioBufferRef>;
```

Re-query native metadata for a live buffer. Prefer **`finalizeLiveAudioBuffer`** for authoritative post-recording `info`. While recording, use **`onFramesAppended.totalSamplesWritten`** for live duration UI when possible.

#### `releasePipelineAudioBuffer(buffer)`

```ts
function releasePipelineAudioBuffer(buffer: PipelineAudioBufferIdSource): Promise<void>;
```

```ts
await releasePipelineAudioBuffer(live);
```

### Live buffer

#### `createEmptyLiveAudioBuffer(options)`

```ts
function createEmptyLiveAudioBuffer(
  options: CreateEmptyLiveAudioBufferOptions
): Promise<LiveAudioBufferRef>;
```

If `options.sampleRate` is omitted, the live buffer defaults to `16000` Hz.

```ts
const live = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  streamEvents: { framesAppended: { enabled: true, minIntervalMs: 0 } },
  onFramesAppended: (e) => console.log(e.frameCount),
});
```

```ts
// Same buffer API: when `segmentation.mode` is `auto` or `manual`, use `onSegment`
// for committed speech slices (see [Live buffer callbacks](#live-buffer-callbacks-onframesappended-vs-onsegment)).
const liveWithSegments = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  channelCount: 1,
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'speech_energy_silence', minSegmentMs: 1000 },
  },
  onSegment: (e) => {
    // cheap: enough for UI timing / count
    console.log('speech segment', e.segmentIndex, 'total=', e.totalSegments);
  },
});
```

**Listener cleanup:** `createEmptyLiveAudioBuffer` returns a ref with an `unsubscribeEvents` function. Calling `live.unsubscribeEvents()` removes **only** the callbacks passed during this `createEmptyLiveAudioBuffer` call.

#### `ingestFileToLiveAudioBuffer(liveBuffer, source, options?)`

```ts
function ingestFileToLiveAudioBuffer(
  liveBuffer: LiveAudioBufferRecordingSource,
  source: FileSource,
  options?: FileIngestOptions
): Promise<FileIngestHandle>;
```

```ts
const ingest = await ingestFileToLiveAudioBuffer(
  live,
  { kind: 'fs', path: '/tmp/voice.opus' },
  {
    autoFinalize: true,
    onProgress: (event) => console.log(event.percent),
  }
);

await ingest.done;
```

Use this when the source audio is still a file and you want downstream native consumers to start processing before the whole file has been decoded.

The file is always decoded (and resampled) to the live buffer's own sample rate, so the samples play at the right speed. `options.targetSampleRateHz` can be omitted (or `0`) for that; any other value than the buffer's rate rejects with `AUDIO_INVALID_ARGUMENT`.

`options.forceMono` can only be `true` (the default): live buffers are mono-only, so the file is always downmixed. `forceMono: false` rejects with `AUDIO_INVALID_ARGUMENT`.

- Source kind: any `FileSource`
- One ingest per live buffer: starting a second one into the same buffer while the first runs rejects with `AUDIO_INVALID_STATE`
- Buffer state: live buffer must still be `recording`
- Progress: `options.onProgress` receives `DecodeProgressEvent`
- Cancellation: `ingest.cancel()` or `options.signal`; `ingest.done` then rejects with `DECODE_CANCELLED` once the native ingest has stopped, so a new ingest into the same buffer can start right after
- Backpressure: with `options.backpressure: 'block'` (the default) the ingest stays at most the ring (`ringMs`) ahead of the slowest reader of the buffer (a PCM player, a native pipeline). It then runs at that reader's pace and waits while the reader is paused; with no reader it runs at full speed. Cancelling, the reader ending or releasing the buffer ends the wait. With `'none'` it always runs at full speed, and readers that fall behind the ring read from the spool.
- Append event: `onFramesAppended` receives `appendKind: 'ingress'`, `ingressSource: 'file_ingest'`
- Completion: `ingest.done` resolves with `FileIngestResult`

Robust stop ordering for active ingest:

```ts
ingest.cancel();
await ingest.done.catch(() => {
  // DECODE_CANCELLED is expected after cancel
});
const finished = await finalizeLiveAudioBuffer(live);
console.log(finished.info.durationUs);
```

Call `finalizeLiveAudioBuffer` only after ingest reached a terminal state. This avoids
producer/finalize races and ensures decode work is stopped before finalization.


#### `subscribeLiveAudioBufferEvents(liveBuffer, callbacks)`

```ts
function subscribeLiveAudioBufferEvents(
  liveBuffer: LiveAudioBufferIdSource,
  callbacks: LiveAudioBufferCallbacks
): () => void;
```

```ts
const unsub = subscribeLiveAudioBufferEvents(live, {
  onFramesAppended: (e) => console.log(e.frameCount),
  // cheap: notify scalars only
  onSegment: (e) => console.log('segment', e.segmentIndex),
  onError: (e) => console.error(e.message, e.liveBufferId),
});

// later:
unsub();
```

Use this for the **advanced "two-level" event story** (shared with `textbuffer`):
1. **Default:** Pass callbacks to `createEmptyLiveAudioBuffer` and use `live.unsubscribeEvents()`.
2. **Advanced:** Attach additional listeners later (e.g. from a different UI component) using `subscribeLiveAudioBufferEvents`. The returned function unregisters **only** the listeners from that specific call.

#### `startMicToLiveAudioBuffer(liveBuffer)` / `stopMicToLiveAudioBuffer()`

```ts
function startMicToLiveAudioBuffer(
  liveBuffer: LiveAudioBufferRecordingSource
): Promise<void>;

function stopMicToLiveAudioBuffer(): Promise<void>;
```

```ts
await startMicToLiveAudioBuffer(live);
await stopMicToLiveAudioBuffer();
```

Append events of the mic follow the buffer's `streamEvents.framesAppended` (or `onFramesAppended`) from `createEmptyLiveAudioBuffer`.

Use `setPipelineAudioRoutePreference(...)` from `react-native-sherpa-onnx/audio` for global input/output preference. It also works while recording (see below).

#### Mic pause, resume, input changes and input loss

"Recording" never means "silently recording nothing". A capture is either recording or paused, and every pause comes with a reason.

```mermaid
stateDiagram-v2
  [*] --> Recording: startMicToLiveAudioBuffer
  Recording --> Recording: input changed (onMicInputChanged)
  Recording --> Paused: pauseMicToLiveAudioBuffer (user)
  Recording --> Paused: call, Siri, another app (interruption)
  Recording --> Paused: input lost (input_lost, onError)
  Paused --> Recording: resumeMicToLiveAudioBuffer
  Recording --> [*]: stopMicToLiveAudioBuffer
  Paused --> [*]: stopMicToLiveAudioBuffer
```

Pause and resume keep ONE recording: the same live buffer, spool, timeline and live recognizer session. While paused nothing is appended and no live results arrive; resume continues feeding the same session. The SDK never resumes by itself.

- **Paused** (`onMicPaused({ reason })`, `reason`: `user`, `interruption`, `input_lost`): `user` after `pauseMicToLiveAudioBuffer()`; `interruption` for a call, Siri, an alarm or another app holding the mic; `input_lost` when no input is left, the recorder died or no audio arrived and one rebuild did not help (on iOS also a media-services reset that cannot be rebuilt). `input_lost` comes with an `onError` event (`AUDIO_MIC_INPUT_LOST`, iOS reset: `AUDIO_MIC_SESSION_RESET_FAILED`). Everything recorded so far is kept. If an input was picked with `setPipelineAudioRoutePreference`, that preference is dropped when the capture ends in `input_lost` (the output preference stays): a choice that delivered no audio does not stick, `resumeMicToLiveAudioBuffer()` and the next recording use the system default input, and the `onError` message names the cleared input (`... (preferred input 10 was cleared)`). Call `listAvailableInputDevices()` again to refresh a picker.
- **Interruption over**: `onMicInterruptionEnded({ shouldResume })` carries the system's resume hint. The capture stays paused until the app calls `resumeMicToLiveAudioBuffer()` (or stops and finalizes as usual).
- **Resumed**: `onMicResumed` fires after a resume.
- **Input changed** (Bluetooth or a wired headset connected or removed, or another input picked with `setPipelineAudioRoutePreference`): the recording continues in the same buffer, spool and stream. `onMicInputChanged({ input, reason })` reports the new input (`id`, `name`, `kind` as in `listAvailableInputDevices`); `input` is `null` when the system reports none.

```ts
const live = await createEmptyLiveAudioBuffer({
  onMicInputChanged: ({ input }) => console.log('input:', input?.name, input?.kind),
  onMicPaused: ({ reason }) => setPaused(reason),
  onMicInterruptionEnded: ({ shouldResume }) => shouldResume && resumeMicToLiveAudioBuffer(),
  onError: ({ code, message }) => console.warn(code, message),
});
```

#### `pauseMicToLiveAudioBuffer()` / `resumeMicToLiveAudioBuffer()` / `getMicCaptureState()`

```ts
function pauseMicToLiveAudioBuffer(): Promise<void>;
function resumeMicToLiveAudioBuffer(): Promise<void>;
function getMicCaptureState(): Promise<{
  state: 'idle' | 'recording' | 'paused';
  pauseReason: 'user' | 'interruption' | 'input_lost' | null;
  liveBufferId: string | null;
}>;
```

```ts
await pauseMicToLiveAudioBuffer(); // anytime while recording
await resumeMicToLiveAudioBuffer(); // any pause reason; same buffer and session
```

`pause` rejects with `AUDIO_INVALID_STATE` when no capture runs. `resume` rejects with `AUDIO_INVALID_STATE` when no capture exists, with `AUDIO_BUFFER_NOT_RECORDING` when the live buffer was finalized meanwhile and with `AUDIO_CAPTURE_FAILED` when the microphone cannot be taken back yet; the capture then stays paused and you can try again. On Android an interruption is reported when another app holds the microphone; a user pause releases the microphone.

Live text results carry the recognizer's per-token `timestampsUs` (`getLiveTextBufferSegments(..., { includeTimestamps: true })`); there are no separate segment start/end fields.

#### `appendSamplesToLiveAudioBuffer(liveBuffer, samples, sampleRate)`

```ts
function appendSamplesToLiveAudioBuffer(
  liveBuffer: LiveAudioBufferRecordingSource,
  samples: Float32Array,
  sampleRate: number
): void;
```

```ts
appendSamplesToLiveAudioBuffer(live, new Float32Array([0.0, 0.1, 0.2]), 16000);
```

A foreign input rate uses streaming linear interpolation. Over successive chunks at the same
input rate the buffer writes `round(totalInputFrames × bufferRate / inputRate)` frames. A very
short chunk can contribute zero frames. Microphone capture keeps its own phase when other audio
is appended to the buffer, and a change in capture rate starts a new phase. An append at the
buffer's own rate also starts a new phase for that input stream.

#### `finalizeLiveAudioBuffer(liveBuffer)`

```ts
function finalizeLiveAudioBuffer(
  liveBuffer: LiveAudioBufferRecordingSource
): Promise<LiveAudioBufferFinishedRef>;
```

```ts
const finished = await finalizeLiveAudioBuffer(live);
console.log(finished.info.durationUs, finished.info.state); // 'finished'
// finished.bufferId — same native id, branded as LiveBufferHandleFinished
```

#### `getLiveAudioBufferSamplesSlice(liveBuffer, startFrame, frameCount)`

```ts
function getLiveAudioBufferSamplesSlice(
  liveBuffer: LiveAudioBufferIdSource,
  startFrame: number,
  frameCount: number
): Float32Array;
```

```ts
const chunk = getLiveAudioBufferSamplesSlice(live, 0, 320);
```

Live buffers are mono, so a frame is one sample: `startFrame` counts from the oldest sample the ring still holds and the result has at most `frameCount` floats.

#### Convert finalized live buffer to file

After `finalizeLiveAudioBuffer`, use `react-native-sherpa-onnx/audio`:

```ts
import { saveAudioAsFile, saveAudioAsWav16k } from 'react-native-sherpa-onnx/audio';

const finished = await finalizeLiveAudioBuffer(live);
await saveAudioAsFile(finished.bufferId, { kind: 'fs', path: '/tmp/live.opus' }, 'opus', {
  outputSampleRateHz: 16000,
});
await saveAudioAsWav16k(finished.bufferId, { kind: 'fs', path: '/tmp/live_16k.wav' });
```

### Conversion: Online buffer <--> Offline buffer

#### `appendOfflineToLiveAudioBuffer(liveBuffer, offlineBuffer)`

```ts
function appendOfflineToLiveAudioBuffer(
  liveBuffer: LiveAudioBufferRecordingSource,
  offlineBuffer: OfflineAudioBufferIdSource
): Promise<void>;
```

```ts
await appendOfflineToLiveAudioBuffer(live, offline);
```

## Formats

`ingestFileToLiveAudioBuffer` uses the same decode table as [offline](audiobuffer-offline.md#formats). Live rings themselves are **float32, mono only** (`channelCount` must be 1). Default live rate **16000**. Mic capture writes PCM at that rate.

Out of scope: stereo live rings; file formats beyond the offline decode list.

## Segmentation

Live audio buffers can attach segmentation behavior at creation time through `CreateEmptyLiveAudioBufferOptions.segmentation`.

- `off`: no segmentation attachment.
- `manual`: segment boundaries are controlled externally.
- `auto`: attach segmentation engine with a speech policy (default evaluator: `speech_energy_silence`).

This is useful when a long-running live session should expose deterministic chunk boundaries to downstream consumers while keeping PCM in native memory.

```ts
const live = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  channelCount: 1,
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'speech_energy_silence', minSegmentMs: 1000 },
  },
  onSegment: (e) => {
    // cheap: enough for UI timing / count
    console.log(
      `[speech segment ${e.segmentIndex}]`,
      `totalSegments=${e.totalSegments}`
    );
  },
});
```

See [segmentation-engine.md](segmentation-engine.md) for the shared policy model and [memory-and-models.md](memory-and-models.md) for memory/OOM planning.

---

## Types and constants

```ts
import type {
  LiveAudioBufferRef, // live buffer ref with info + recording handle
  LiveAudioBufferFinishedRef, // bufferId + info after finalizeLiveAudioBuffer
  LiveAudioBufferInfo, // metadata for live ring/spool buffer
  LiveAudioBufferIdSource, // ref/handle/id accepted by live APIs
  LiveAudioBufferRecordingSource, // recording-only source accepted by append/finalize APIs
  CreateEmptyLiveAudioBufferOptions, // options for createEmptyLiveAudioBuffer
  LiveAudioBufferFramesAppendedEvent, // producer-agnostic append event payload
  LiveAudioBufferSegmentEvent, // notify-only speech-segment commit (`onSegment`)
  LiveAudioBufferErrorEvent, // error event payload for live buffer (`code` set for mic input loss)
  LiveAudioMicInputChangedEvent, // mic input changed while recording (`onMicInputChanged`)
  LiveAudioMicPausedEvent, // capture paused, with reason (`onMicPaused`)
  LiveAudioMicResumedEvent, // capture resumed (`onMicResumed`)
  MicCaptureState, // result of getMicCaptureState
  LiveAudioMicInterruptionEndedEvent, // interruption over, `shouldResume` hint (`onMicInterruptionEnded`)
  FileIngestHandle, // controls active file ingest into live buffer
  FileIngestOptions, // options for ingestFileToLiveAudioBuffer
  PipelineAudioBufferInfo, // offline/live metadata union for info APIs
  PipelineAudioErrorCode, // string union of audio error codes
} from 'react-native-sherpa-onnx/audiobuffer';

import {
  subscribeLiveAudioBufferEvents, // attach additional listeners beyond create-time callbacks
} from 'react-native-sherpa-onnx/audiobuffer';
```

### Additional exported types

- `LiveBufferState` — Recording or finished state reported by a live audio buffer.
- `LiveAudioAppendKind`, `LiveAudioIngressSource`, `LiveAudioPipelineWriter` — Distinguish ingress appends, pipeline writes, and mixed appends and identify their sources.
- `LiveAudioMicInput`, `MicPauseReason` — Active mic route description and reason reported by pause events.
- `AudioSegmentationMode`, `AudioSegmentationConfig` — Mode and configuration for automatic or manual audio segmentation.
- `FileIngestStatus` — Live file-ingest progress, including frame counts and whether ingest is still running.
- `StreamEventSpec` — Enables an event stream and sets its minimum notification interval in milliseconds.
- `StreamingPipelineCompletionReason`, `StreamingPipelineErrorBuffer` — Why a streaming operation completed and which buffer was involved in an error.

## Error codes

| Code | Meaning |
| --- | --- |
| `AUDIO_BUFFER_NOT_FOUND` | Referenced pipeline audio buffer id does not exist |
| `AUDIO_BUFFER_KIND_MISMATCH` | Buffer kind does not match the called API (offline vs live) |
| `AUDIO_INVALID_ARGUMENT` | Invalid buffer id/argument passed to API |
| `AUDIO_CAPTURE_FAILED` | Microphone capture failed to start or continue. On iOS the message names the failing step and its OSStatus (number and four-char code, for example `AudioQueueStart failed (OSStatus -66681 ...)`); transient session statuses get one start retry after re-activating the audio session |
| `AUDIO_MIC_INPUT_LOST` | Delivered through `onError` after the capture had started: no input is available any more, or the recorder died / delivered no audio and one rebuild did not help. The capture is paused (`input_lost`), the audio so far is kept, and a preferred input is cleared (the message says which) |
| `AUDIO_MIC_SESSION_RESET_FAILED` | iOS, delivered through `onError`: the audio session or capture could not be rebuilt after the media services were reset. The capture is paused (`input_lost`), the audio so far is kept |
| `AUDIO_INVALID_STATE` | Live buffer is not in the required state (for example it must be finished but still records), or no mic capture runs |
| `AUDIO_BUFFER_NOT_RECORDING` | The operation needs a recording live buffer but it is finalized (append samples, append an offline buffer, start or resume mic capture, file ingest) |
| `DECODE_NOT_FOUND` | Ingest source file not found or not accessible |
| `DECODE_OPEN_FAILED` | Ingest source could not be opened/probed |
| `DECODE_NO_AUDIO_STREAM` | Ingest source has no audio stream |
| `DECODE_CODEC_UNSUPPORTED` | Ingest source codec could not be initialized/decoded |
| `DECODE_FAILED` | Ingest decode loop failed while reading frames |
| `DECODE_RESAMPLE_FAILED` | Ingest resample/downmix stage failed |
| `DECODE_CANCELLED` | Ingest/decode cancelled via signal or cancel call (`name: 'AbortError'`) |
| `DECODE_INTERNAL_ERROR` | Generic native decode/ingest failure |

---

## See also

- [Pipeline audio buffers — offline](audiobuffer-offline.md)
- [Streaming STT](stt-streaming.md)
- [Offline STT / buffers](stt-offline.md)
- [PCM Player (`react-native-sherpa-onnx/pcm`)](pcm-player.md)

## Use case examples

<details>
<summary>Live ingest from file into streaming STT pipeline</summary>

```ts
const live = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const textOut = await createEmptyLiveTextBuffer({
  maxSegments: 2048,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`stt #${e.segmentIndex}`);
    // only when you need richness:
    const seg = await readLiveTextSegment(e);
    console.log('[stt segment]', seg?.text);
  },
});
const stt = await createStreamingStt({
  modelSource: { kind: 'app', base: 'apkAsset', path: 'models/streaming-stt' },
  modelType: 'auto',
});

const pipeline = await stt.transcribe(live, textOut, { chunkSize: 3200 });
const ingest = await ingestFileToLiveAudioBuffer(
  live,
  { kind: 'fs', path: '/tmp/session.wav' },
  { autoFinalize: true }
);

await ingest.done;
await pipeline.flush();
await pipeline.stop();
```

</details>

<details>
<summary>Append offline clip into live buffer for downstream consumers</summary>

```ts
const offline = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/tmp/clip.wav' });
const live = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
await appendOfflineToLiveAudioBuffer(live, offline);
const finished = await finalizeLiveAudioBuffer(live);
console.log(finished.info.durationUs);
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
