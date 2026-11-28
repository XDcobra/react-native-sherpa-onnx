# Pipeline video buffers — live / streaming (`videobuffer`)

## Introduction

**Live** native video buffers: an encoded packet ring plus an optional spool, filled by file ingest or a native producer, with the lifecycle **`recording` → `finished`**. Used for a live [preview](videopreview.md), a live AudioBuffer tap for streaming STT, and after finalize for the same **offline** OCR / STT / export calls as a file.

**Import path:** `react-native-sherpa-onnx/videobuffer`

For immutable file-backed clips, see [Pipeline video buffers — offline](videobuffer-offline.md). After **`finalizeLiveVideoBuffer`** the same id is a **finished** live buffer, which the offline APIs accept.

---

## Concepts

| Kind | Id prefix | State | Typical use |
| --- | --- | --- | --- |
| **[Offline buffer](videobuffer-offline.md)** | `vid_off_<uuid>` | `immutable` | Batch OCR/STT, export, preview of a completed take. |
| **[Live buffer](videobuffer-streaming.md)** | `vid_live_<uuid>` | `recording` → `finished` | Ingest while previewing; tap audio live; finalize, then treat as offline. |

**Offline and live work together:** ingest or camera → live id → [preview](videopreview.md) / `createLiveAudioBufferFromLiveVideo` while recording → `finalizeLiveVideoBuffer` → pass the **finished** ref into the [offline](videobuffer-offline.md) image / audio / export APIs.

**Why this is fast:** JS sends **ids and control calls**. Encoded packets stay native, and JS events carry metadata (`liveEdgeUs`, frame counts), not pixels.

**Requirements:**

- **FFmpeg for file ingest and the audio tap.** `ingestFileToLiveVideoBuffer` and `createLiveAudioBufferFromLiveVideo` reject with `VIDEO_FFMPEG_DISABLED` when FFmpeg is compiled out. A live buffer filled by a native producer still works. See [disable-ffmpeg.md](disable-ffmpeg.md).
- **Decoding** (preview, frame APIs after finalize) uses the shared codec layer with the buffer's `decodePolicy` (default `preferHardware`, see [codecs.md](codecs.md)). Ingest stores packets and decodes nothing.
- **Time axis:** events, keyframes and the seekable window are in **microseconds** (`liveEdgeUs`, `fromUs` / `toUs`). The live audio tap is an AudioBuffer (PCM).

**Frame order:** packets arrive in decode order; the buffer orders the frames by presentation time, like an offline buffer of the same clip, so seeks, frames at a time, keyframe times and exports match it. With B-frames a frame that arrives after a later one takes its place before it, so while recording the `frameIndex` of the newest few frames can grow by one until the B-frames shown before them have arrived. Address a frame by its time (`ptsUs`), not by an index read earlier.

---

## `info` lifecycle (live buffers)

`LiveVideoBufferRef.info` is **not** a live view of native state.

| When | What `info` means |
| --- | --- |
| **`createEmptyLiveVideoBuffer`** | Snapshot at creation (`state: 'recording'`, `frameCount: 0`). |
| **While recording** | Stale unless you call `getPipelineVideoBufferInfo`. Prefer **`subscribeLiveVideoBufferEvents`** (`liveEdgeUs`, `totalFramesWritten`) for UI. `ingestFileToLiveVideoBuffer` resolves with a fresh info when the ingest completes. |
| **`finalizeLiveVideoBuffer`** | Returns **`LiveVideoBufferFinishedRef`** with **fresh** `info` (`state: 'finished'`). Use this, not the recording ref's cached `info`. |
| **Any time** | `getPipelineVideoBufferInfo` re-queries native metadata. |

While `state === 'recording'`, the seekable media is the **ring + spool window** (`seekableStartUs` / `seekableEndUs`), not always the whole session. A decode of a time before the window rejects with `VIDEO_FRAME_EVICTED`.

---

## Ring window vs spool retention

The ring keeps the newest `ringMs` of **encoded** video in RAM. `retention` decides what happens to packets that leave it:

| `retention` | What is kept | Use |
| --- | --- | --- |
| `'session'` (default) | Everything, spooled to disk for the session. | Finalize and run OCR / STT / export over the whole take. |
| `'none'` | The ring only. Older frames are evicted. | Live preview only; lowest disk use. |
| `{ mode: 'maxDuration', maxMs }` | The newest `maxMs` (`> 0`). | A rolling window (keep the last N seconds). |
| `{ mode: 'path', directory }` | Everything, spooled under `directory`. | The session spool in a folder you choose. |

With `maxDuration` older data is deleted while recording, in whole pieces that start on a keyframe and are a quarter of `maxMs` long, or one keyframe interval if that is longer; the spool holds up to `maxMs` plus one such piece (for `maxMs: 2000` and a keyframe each second: 2 s to 3 s). Each deletion emits `spoolOverflow`; `seekableStartUs` moves forward, and an older time rejects with `VIDEO_FRAME_EVICTED`.

A smaller `ringMs` uses less RAM; with `retention: 'none'` it also evicts sooner.

---

## Main API (summary)

### General

- `getPipelineVideoBufferInfo`, `getVideoKeyframeTimes`, `releasePipelineVideoBuffer`

### Live buffer

- `createEmptyLiveVideoBuffer`, `ingestFileToLiveVideoBuffer`, `subscribeLiveVideoBufferEvents`, `finalizeLiveVideoBuffer`
- `createLiveAudioBufferFromLiveVideo` (live audio tap into a live AudioBuffer)

Types: see [`src/videobuffer/types.ts`](../src/videobuffer/types.ts). Live arguments accept **`LiveVideoBufferIdSource`**: the ref, a recording / finished handle, or a raw string id.

---

## Quick start

Typical session: create a live buffer, subscribe, ingest a file (stand-in for a camera producer), tap audio, then finalize and run the same offline OCR / STT path.

```ts
import {
  createEmptyLiveVideoBuffer,
  createLiveAudioBufferFromLiveVideo,
  createOfflineAudioBufferFromVideo,
  createOfflineImageBufferFromVideo,
  finalizeLiveVideoBuffer,
  getPipelineVideoBufferInfo,
  getVideoKeyframeTimes,
  ingestFileToLiveVideoBuffer,
  releasePipelineVideoBuffer,
  subscribeLiveVideoBufferEvents,
} from 'react-native-sherpa-onnx/videobuffer';
import { releasePipelineImageBuffer } from 'react-native-sherpa-onnx/imagebuffer';
import { releasePipelineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';

// Ring = the last 10 s of encoded video in RAM; `session` spools the rest.
const live = await createEmptyLiveVideoBuffer({ ringMs: 10_000, retention: 'session' });

const stopEvents = subscribeLiveVideoBufferEvents(live, (e) => {
  if (e.type === 'packetsAppended') console.log('edge', e.liveEdgeUs, e.totalFramesWritten);
  if (e.type === 'spoolError') console.warn('spool I/O');
});

// File → live. `realtime` paces packets on the wall clock; `asFast` (default) does not.
const ingested = await ingestFileToLiveVideoBuffer({ kind: 'fs', path: '/tmp/clip.mp4' }, live, {
  pacing: 'realtime',
});

// Live PCM tap → live AudioBuffer (streaming STT). Recording only.
const tap = await createLiveAudioBufferFromLiveVideo(live, { targetSampleRateHz: 16000 });

const keys = await getVideoKeyframeTimes(live, {
  fromUs: ingested.seekableStartUs ?? 0,
  toUs: ingested.seekableEndUs ?? 0,
});

// Seal the session; the offline APIs accept the finished ref.
const finished = await finalizeLiveVideoBuffer(live);
stopEvents();
await tap.stop();

const images = await createOfflineImageBufferFromVideo(finished, { sampling: 'keyframes', maxSide: 1280 });
const extract = await createOfflineAudioBufferFromVideo(finished, { targetSampleRateHz: 16000 });

await releasePipelineVideoBuffer(finished);
await releasePipelineImageBuffer(images);
await releasePipelineAudioBuffer(extract.audio);
await releasePipelineAudioBuffer(tap.audio);
```

Pattern: **create empty → subscribe → ingest / produce → (optional live audio / preview) → finalize → offline APIs → release**.

---

## API reference

All signatures below are exported from `react-native-sherpa-onnx/videobuffer`. Live arguments accept `LiveVideoBufferIdSource` unless noted.

Ref-first usage is recommended. Malformed ids reject early with `VIDEO_INVALID_ARGUMENT`.

### General

#### `getPipelineVideoBufferInfo(source)`

```ts
function getPipelineVideoBufferInfo(source: PipelineVideoBufferIdSource): Promise<PipelineVideoBufferInfo>;
```

```ts
const info = await getPipelineVideoBufferInfo(live); // { kind: 'liveVideoBuffer', state: 'recording', liveEdgeUs, … }
```

Fresh metadata of a live (or offline) buffer: use it for a snapshot later than the create-time `info` (see [`info` lifecycle](#info-lifecycle-live-buffers)); for a UI that follows the recording, prefer the [events](#js-events).

**Returns** (`LiveVideoBufferInfo`)

| Field | Meaning |
| --- | --- |
| `kind` / `state` | `'liveVideoBuffer'` / `'recording'` \| `'finished'`. |
| `frameCount` | Frames currently in the **window** (ring + spool). |
| `totalFramesWritten` | Session total, including the evicted prefix. |
| `ringEvictedFrames` | Frames that left the RAM ring. |
| `hasActiveSpool` | `true` when retention is not `'none'`. |
| `liveEdgeUs` | Where the latest video frame ends: its PTS plus one frame interval (the shortest step among the latest frames, at most the nominal one). A gap in the picture or the B-frame order does not move it past the latest frame. `seekableEndUs` is the same while the ring holds the latest frame. After finalize it is the buffer's one end: the preview's duration, `seekableEndUs`, an export's end and frame sampling to the end all use it. |
| `seekableStartUs` / `seekableEndUs` | Currently seekable window (µs). |
| `decoder` | The codec decision for the buffer's frames (`CodecDecision`, see [codecs.md](codecs.md)), when one was made. |
| `audio` | Same shape as offline (`VideoAudioTrackInfo`); `null` until the first audio packet. `startUs` / `durationUs` run from the first real sample (after the encoder priming the container declares) to the end of the newest audio packet, so a finished buffer reports the audio its file does: a clip whose sound and picture end together ends its audio at `liveEdgeUs`; sound that ends earlier keeps its earlier end, and sound that goes on after the picture keeps its later end. A buffer that dropped its first audio (ring-only or `maxDuration`) reports the audio it still holds: `startUs` is then the start of its oldest audio packet, where the [tap](#live-audio-tap) and the offline extract start too. |

#### `getVideoKeyframeTimes(source, range, maxCount?)`

```ts
function getVideoKeyframeTimes(
  source: PipelineVideoBufferIdSource,
  range: { fromUs: number; toUs: number },
  maxCount?: number // default 64
): Promise<number[]>;
```

```ts
const keysUs = await getVideoKeyframeTimes(live, { fromUs: 0, toUs: info.liveEdgeUs ?? 0 });
```

Keyframe times (µs, ascending) inside the **currently seekable** window, for scrub marks or `sampling: 'times'`. After finalize the window is the finished session (as retention kept it).

#### `releasePipelineVideoBuffer(source)`

```ts
function releasePipelineVideoBuffer(source: PipelineVideoBufferIdSource): Promise<void>;
```

```ts
await releasePipelineVideoBuffer(live);
```

Stops an ingest, drops the ring and the spool, and invalidates the id. Unsubscribe events and `destroy()` preview players of the buffer first ([videopreview.md](videopreview.md)).

### Live buffer

#### `createEmptyLiveVideoBuffer(options?)`

```ts
function createEmptyLiveVideoBuffer(options?: CreateEmptyLiveVideoBufferOptions): Promise<LiveVideoBufferRef>;
```

```ts
const live = await createEmptyLiveVideoBuffer({ ringMs: 10_000, retention: 'session' });
```

Creates a `recording` buffer with no packets, for a native producer or `ingestFileToLiveVideoBuffer` to fill.

**`options`** (`CreateEmptyLiveVideoBufferOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `ringMs` | `10000` | Milliseconds of **encoded** video kept in the RAM ring. |
| `retention` | `'session'` | `'session'` \| `'none'` \| `{ mode: 'maxDuration', maxMs }` \| `{ mode: 'path', directory }`; see [Ring window vs spool retention](#ring-window-vs-spool-retention). A `maxMs` that is not `> 0` or a missing `directory` → `VIDEO_INVALID_ARGUMENT`. |
| `decodePolicy` | `preferHardware` | Decoder cascade for the buffer's frames ([codecs.md](codecs.md)). |

Decoder budgets and the default policies are set with [`configureCodecs`](codecs.md): a preview decodes as `video.display` (budget `hwVideoDisplay`), OCR / export after finalize as `video.decode` (budget `hwVideoDecode`) (see the [offline page](videobuffer-offline.md#budgets)).

#### `ingestFileToLiveVideoBuffer(source, live, options?)`

```ts
function ingestFileToLiveVideoBuffer(
  source: FileSource,
  live: LiveVideoBufferIdSource,
  options?: IngestFileToLiveOptions
): Promise<LiveVideoBufferInfo>;
```

```ts
const info = await ingestFileToLiveVideoBuffer({ kind: 'fs', path: '/tmp/clip.mp4' }, live, { pacing: 'realtime' });
```

Feeds a file into a recording buffer, as a stand-in for a camera or to replay a take live. It resolves with a fresh info when the file is in. Other calls (`getPipelineVideoBufferInfo`, `createVideoPreviewPlayer`, `finalizeLiveVideoBuffer`, …) answer while a `realtime` ingest runs. `finalizeLiveVideoBuffer` during the ingest stops it: the packets in so far stay, and the ingest resolves with the finished info. `releasePipelineVideoBuffer` during the ingest stops it with `VIDEO_BUFFER_NOT_FOUND`. One ingest per buffer at a time: a second one rejects with `VIDEO_BUFFER_INVALID_STATE` (await the first). A finished buffer → `VIDEO_BUFFER_INVALID_STATE`; a string path → `VIDEO_INVALID_ARGUMENT`.

`source` is a `FileSource` ([fileio.md](fileio.md)), opened like [`createOfflineVideoBufferFromFile`](videobuffer-offline.md#createofflinevideobufferfromfilesource-options) opens it.

**`options`** (`IngestFileToLiveOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `pacing` | `'asFast'` | `'asFast'`: as fast as the file reads (catch-up). `'realtime'`: each packet is due when the newest frame so far is due, on the wall clock from the first, so the ingest takes the clip's duration, also with B-frames (a preview looks like playback). |
| `includeAudio` | `true` | `false`: video only; the live audio tap and preview audio are absent. `true`: all of the file's audio goes in, also the sound after the last frame (a low frame rate, or sound longer than the picture); with `'realtime'` it comes in at its own time. |

#### `subscribeLiveVideoBufferEvents(live, onEvent)`

```ts
function subscribeLiveVideoBufferEvents(
  live: LiveVideoBufferIdSource,
  onEvent: (event: LiveVideoBufferEvent) => void
): () => void; // unsubscribe
```

```ts
const stop = subscribeLiveVideoBufferEvents(live, (e) => console.log(e.type, e.liveEdgeUs));
```

Follows a recording buffer from JS (live edge, frame counts, spool and tap warnings) without polling. Events of other buffers are not delivered. Keep the returned function and call it to unsubscribe; the ref's `unsubscribeEvents` does not remove this subscription. Event types: [JS Events](#js-events).

#### `finalizeLiveVideoBuffer(live)`

```ts
function finalizeLiveVideoBuffer(live: LiveVideoBufferIdSource): Promise<LiveVideoBufferFinishedRef>;
```

```ts
const finished = await finalizeLiveVideoBuffer(live);
```

Ends the recording: it stops an ingest and freezes the buffer as `finished`. The returned ref carries fresh `info` and is an `OfflineVideoBufferIdSource`, so it goes into the [offline](videobuffer-offline.md) `createOfflineImageBufferFromVideo`, `createOfflineAudioBufferFromVideo`, `exportVideoFrame`, `exportVideo` and preview. A second finalize → `VIDEO_BUFFER_INVALID_STATE`.

### Conversion: Live video buffer --> Live audio buffer

#### `createLiveAudioBufferFromLiveVideo(live, options?)`

```ts
function createLiveAudioBufferFromLiveVideo(
  live: LiveVideoBufferIdSource,
  options?: CreateLiveAudioBufferFromLiveVideoOptions
): Promise<{ audio: LiveAudioBufferRef; mediaStartUs: number; stop(): Promise<void> }>;
```

```ts
const tap = await createLiveAudioBufferFromLiveVideo(live, { targetSampleRateHz: 16000 });
```

Taps the audio of a **recording** buffer into a [live AudioBuffer](audiobuffer-streaming.md), for streaming STT or a live waveform while the video records. A finished buffer rejects with `VIDEO_BUFFER_INVALID_STATE`: use `createOfflineAudioBufferFromVideo` there. Where the tap starts and how gaps are reported: [Live audio tap](#live-audio-tap).

**`options`** (`CreateLiveAudioBufferFromLiveVideoOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `targetSampleRateHz` | `16000` | Tap rate; `0` keeps the clip's audio rate; `> 0` an exact rate. |
| `ringMs` | `60000` | RAM ring of the tap's live AudioBuffer, in ms (its `ringMs`, as for `createEmptyLiveAudioBuffer`). |

A negative or non-finite rate, a `ringMs` that is not a finite number `> 0`, or a `startAt` option (the tap always starts at the oldest audio held) → `VIDEO_INVALID_ARGUMENT`. No audio track → `VIDEO_NO_AUDIO_TRACK`; an audio codec the SDK cannot decode → `VIDEO_AUDIO_CODEC_UNSUPPORTED`. When the tap cannot start, its live AudioBuffer is released before the call rejects.

**Returns**

| Field | Meaning |
| --- | --- |
| `audio` | Live AudioBuffer ref. Release it with `releasePipelineAudioBuffer` after `stop()`. |
| `mediaStartUs` | Video-timeline time of PCM sample 0 (µs), see [Live audio tap](#live-audio-tap). |
| `stop()` | Ends the tap and finalizes the live AudioBuffer. |

---

## Live audio tap

- **Start.** The tap starts at the oldest audio the live buffer still holds and reads on from there: on a ring-only or `maxDuration` buffer that is later than the clip's start, and `mediaStartUs` says where. At the clip's start `mediaStartUs` is the first sample after the encoder priming the container declares (0 for AAC with an MP4 edit list).
- **Pre-roll.** A ring-only buffer keeps, of the audio before its oldest frame, the packet that holds that frame's time and the one before it. At the clip's start that is the packet with the encoder priming, so the tap of a ring that still holds the whole clip delivers the same PCM as the tap of a spooled buffer.
- **Gaps.** Audio the buffer drops before the tap reads it is skipped, not filled with silence. Each skip of more than 1 ms emits `audioTapGap` on `subscribeLiveVideoBufferEvents`: from PCM sample `sampleIndex` on, the media time is `mediaTimeUs` (and runs on with the samples), and `skippedUs` of audio is missing before it.
- **Timing.** Sample `i` before the first gap is at `mediaStartUs + i / sampleRate × 1 000 000` (µs).
- **One tap per buffer.** A second call stops the first tap's reads.

```ts
const stopEvents = subscribeLiveVideoBufferEvents(live, (e) => {
  if (e.type === 'audioTapGap') console.warn('tap gap', e.sampleIndex, e.mediaTimeUs, e.skippedUs);
});
```

## Formats

File ingest accepts the containers and codecs of the [offline page](videobuffer-offline.md#formats): MP4, MOV, M4V, 3GP, MKV, WebM with H.264, HEVC or VP9; other files reject with `VIDEO_CODEC_UNSUPPORTED` / `VIDEO_NO_VIDEO_TRACK` / `VIDEO_CONTAINER_UNSUPPORTED`. Packets stay encoded until a preview or a frame API decodes them.

After `finalizeLiveVideoBuffer`, export is the same [`exportVideo`](videobuffer-offline.md#exportvideovideo-output-format-options) call as offline. A recording buffer is rejected there (`VIDEO_BUFFER_INVALID_STATE`).

Out of scope: appending packets from JS, VP8 / AV1.

## JS Events

Live video does **not** push pixels to JS. Subscribe with `subscribeLiveVideoBufferEvents`; call the returned function to unsubscribe.

| Event type | Payload fields | Fires when | Notes |
| --- | --- | --- | --- |
| `packetsAppended` | `liveEdgeUs`, `frameCount`, `totalFramesWritten` | A frame entered the buffer | Not for the frames before the first keyframe. |
| `gopCommitted` | `liveEdgeUs`, `frameCount` | A GOP is complete: the next keyframe arrived, or the buffer was finalized | |
| `spoolOverflow` | `totalFramesWritten` | A `maxDuration` spool deleted its oldest data, or the spool writer fell behind and dropped packets up to the next keyframe | `seekableStartUs` moves forward. |
| `spoolError` | — | Spool I/O failed | A later call may reject with `VIDEO_SPOOL_IO`. |
| `finished` | `frameCount` | After a successful finalize (after the last `gopCommitted`) | |
| `audioTapGap` | `sampleIndex`, `mediaTimeUs`, `skippedUs` | The [audio tap](#live-audio-tap) skipped audio the buffer had dropped | |

Every event carries `liveBufferId` (`LiveVideoBufferEvent`). `frameCount` is the frames in the buffer's timeline, as `getPipelineVideoBufferInfo` reports it; `totalFramesWritten` also counts the frames before the first keyframe; `liveEdgeUs` is where the newest frame ends.

```ts
const stop = subscribeLiveVideoBufferEvents(live, (e) => {
  if (e.type === 'packetsAppended') updateRecordingUi(e.liveEdgeUs, e.totalFramesWritten);
});
// …
stop();
```

While recording, prefer these events for UI over the create-time `info`. After finalize, use the returned `LiveVideoBufferFinishedRef.info`. Audio extract from a finished buffer reports through `onProgress` / `signal` ([offline JS Events](videobuffer-offline.md#js-events)); the preview through `player.addListener` ([videopreview.md](videopreview.md)).

## Types and constants

```ts
import type {
  LiveVideoBufferRef, // { bufferId, info, unsubscribeEvents } while recording
  LiveVideoBufferFinishedRef, // { bufferId, info } after finalize; accepted by offline APIs
  LiveVideoBufferHandle, // branded vid_live_ id (recording or finished)
  LiveVideoBufferHandleRecording, // branded id of a recording buffer
  LiveVideoBufferHandleFinished, // branded id of a finished buffer
  LiveVideoBufferIdSource, // ref, handle or raw id accepted by live APIs
  LiveVideoBufferInfo, // metadata (kind 'liveVideoBuffer', state, window, audio)
  PipelineVideoBufferInfo, // offline | live info union
  PipelineVideoBufferIdSource, // ref / info / handle / id accepted by shared APIs
  VideoRetention, // 'session' | 'none' | { mode: 'maxDuration', maxMs } | { mode: 'path', directory }
  CreateEmptyLiveVideoBufferOptions, // ringMs, retention, decodePolicy
  IngestFileToLiveOptions, // pacing, includeAudio
  LiveVideoBufferEvent, // event payload (type, liveBufferId, counts, tap gap fields)
  LiveVideoBufferEventType, // 'packetsAppended' | 'gopCommitted' | 'spoolOverflow' | 'spoolError' | 'finished' | 'audioTapGap'
  CreateLiveAudioBufferFromLiveVideoOptions, // targetSampleRateHz, ringMs
  VideoAudioTrackInfo, // info.audio
} from 'react-native-sherpa-onnx/videobuffer';
```

## Error codes

The codes are the `VideoBufferErrorCode` constants (`VideoBufferErrorCode.BUFFER_NOT_FOUND` is `VIDEO_BUFFER_NOT_FOUND`), see [offline — Error codes](videobuffer-offline.md#error-codes).

| Code | Meaning |
| --- | --- |
| `VIDEO_INVALID_ARGUMENT` | Malformed id; bad `ringMs`, retention, pacing or tap rate; a string path. |
| `VIDEO_BUFFER_NOT_FOUND` | Released or unknown id (also an ingest whose buffer was released). |
| `VIDEO_BUFFER_KIND_MISMATCH` | Offline id passed to a live-only API. |
| `VIDEO_BUFFER_INVALID_STATE` | Ingest or tap on a **finished** buffer; a second ingest while one runs; finalize twice; offline extract / export of a **recording** buffer. |
| `VIDEO_FFMPEG_DISABLED` | File ingest or live audio tap with FFmpeg compiled out. |
| `VIDEO_CONTAINER_UNSUPPORTED` | Ingest container not supported. |
| `VIDEO_NO_VIDEO_TRACK` | Ingest file has no video. |
| `VIDEO_NO_AUDIO_TRACK` | Live audio tap, but the buffer has no (decodable) audio track. |
| `VIDEO_CODEC_UNSUPPORTED` | Video codec not H.264 / HEVC / VP9. |
| `VIDEO_AUDIO_CODEC_UNSUPPORTED` | Tap / extract codec the SDK cannot decode. |
| `VIDEO_FRAME_EVICTED` | Decode of a time that left the ring (and was not spooled), an audio extract of a finished buffer over a range whose audio it dropped, or an `exportVideo` of a finished buffer whose `fromUs` is before `seekableStartUs` (or `toUs` at or before it). Raise `ringMs` or use `retention: 'session'` / `maxDuration`. |
| `VIDEO_SPOOL_IO` | Spool read / write failed. |
| `VIDEO_FILE_CORRUPT` | Ingest demux failed. |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | Process decode / RGB budget exceeded. See [offline — Budgets](videobuffer-offline.md#budgets). |
| `VIDEO_INTERNAL_ERROR` | Native create, ingest, finalize or tap failed unexpectedly. |

Offline extract / export codes after finalize: [videobuffer-offline.md](videobuffer-offline.md#error-codes). Preview: [videopreview.md](videopreview.md#error-codes).

## See also

- [Pipeline video buffers — offline](videobuffer-offline.md)
- [Video preview](videopreview.md) (`seekToLiveEdge`, display decoder budget)
- [Pipeline audio buffers — live / streaming](audiobuffer-streaming.md)
- [fileio.md](fileio.md) (`FileSource`)
- [Disabling FFmpeg](disable-ffmpeg.md)

## Use case examples

<details>
<summary>Live preview while ingesting in realtime</summary>

```ts
const live = await createEmptyLiveVideoBuffer({ retention: 'session' });
const player = await createVideoPreviewPlayer(live, { audio: { source: 'track' } });
await player.play();
await ingestFileToLiveVideoBuffer({ kind: 'fs', path: '/tmp/clip.mp4' }, live, { pacing: 'realtime' });
await player.seekToLiveEdge();
```

</details>

<details>
<summary>Keep only the last 30 seconds</summary>

```ts
const live = await createEmptyLiveVideoBuffer({
  ringMs: 8_000,
  retention: { mode: 'maxDuration', maxMs: 30_000 },
});
```

</details>

<details>
<summary>Streaming STT from a recording take</summary>

```ts
const live = await createEmptyLiveVideoBuffer();
await ingestFileToLiveVideoBuffer({ kind: 'fs', path: '/tmp/clip.mp4' }, live, { pacing: 'realtime' });
const tap = await createLiveAudioBufferFromLiveVideo(live, { targetSampleRateHz: 16000 });
// pass tap.audio into streaming STT (see stt-streaming.md)
await tap.stop();
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
