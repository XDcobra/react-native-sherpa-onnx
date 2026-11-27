# Pipeline video buffers — live / streaming (`videobuffer`)

## Introduction

**Live** native video buffers: encoded ring plus optional spool, file ingest (or a native producer), and a lifecycle **`recording` → `finished`**. Used for live preview, a live AudioBuffer tap, and then **offline** OCR/STT/export after finalize.

**Import path:** `react-native-sherpa-onnx/videobuffer`

For immutable file-backed clips, see [Pipeline video buffers — offline](videobuffer-offline.md). After **`finalizeLiveVideoBuffer`**, the same id is a **finished** live buffer and is accepted by the offline APIs.

| Constraint | Effect on API use |
| --- | --- |
| **HW decode only** | Preview and post-finalize frame APIs need a device HW codec. File **ingest** still works without HW (packets are stored, not decoded). |
| **FFmpeg required for file ingest** | `ingestFileToLiveVideoBuffer` rejects with `VIDEO_FFMPEG_DISABLED` when FFmpeg is compiled out. A live buffer filled by a native producer (no file demux) still works. See [disable-ffmpeg.md](disable-ffmpeg.md). |
| **Time axis** | Events and keyframes use **microseconds** (`liveEdgeUs`, `fromUs` / `toUs`). Live audio tap is an AudioBuffer (PCM). |

---

## Concepts

| Kind | Id prefix | State | Typical use |
| --- | --- | --- | --- |
| **[Offline buffer](videobuffer-offline.md)** | `vid_off_<uuid>` | `immutable` | Batch OCR/STT, export, preview of a completed take. |
| **[Live buffer](videobuffer-streaming.md)** | `vid_live_<uuid>` | `recording` → `finished` | Ingest while previewing; tap audio live; finalize → treat as offline. |

**Offline and live work together:** ingest or camera → live id → [preview](videopreview.md) / `createLiveAudioBufferFromLiveVideo` while recording → `finalizeLiveVideoBuffer` → pass the **finished** ref into [offline](videobuffer-offline.md) image/audio/export APIs.

**Why this is fast:** JS sends **ids and control calls**. Encoded packets stay native. JS events carry metadata (`liveEdgeUs`, frame counts), not pixels.

**Frame order:** packets arrive in decode order; the buffer orders the frames by presentation time, like an offline buffer of the same clip, so seeks, frames at a time, keyframe times and exports match it. With B-frames a frame that arrives after a later one takes its place before it, so while recording the `frameIndex` of the newest few frames can grow by one until the B-frames shown before them have arrived. Address a frame by its time (`ptsUs`), not by an index read earlier.

| Containers (file ingest) | Video codecs (v1) | Rejects |
| --- | --- | --- |
| MP4, MOV, M4V, 3GP, MKV, WebM | H.264, HEVC, VP9 | Same as offline: `VIDEO_CODEC_UNSUPPORTED` / `VIDEO_NO_VIDEO_TRACK` / `VIDEO_CONTAINER_UNSUPPORTED`. |

---

## `info` lifecycle (live buffers)

`LiveVideoBufferRef.info` is **not** a live view of native state.

| When | What `info` means |
| --- | --- |
| **`createEmptyLiveVideoBuffer`** | Snapshot at creation (`state: 'recording'`, `frameCount: 0`). |
| **While recording** | Stale unless you call `getPipelineVideoBufferInfo`. Prefer **`subscribeLiveVideoBufferEvents`** (`liveEdgeUs`, `totalFramesWritten`) for UI. `ingestFileToLiveVideoBuffer` returns a fresh info snapshot when ingest completes. |
| **`finalizeLiveVideoBuffer`** | Returns **`LiveVideoBufferFinishedRef`** with **fresh** `info` (`state: 'finished'`). Use this — not the recording ref’s cached `info`. |
| **Any time** | `getPipelineVideoBufferInfo` re-queries native metadata. |

While `state === 'recording'`, seekable media is the **ring + spool window** (`seekableStartUs` / `seekableEndUs`), not always the full session. Evicted prefix → `VIDEO_FRAME_EVICTED` on decode of old PTS.

---

## Quick start

Typical session: create a live buffer, subscribe, ingest a file (stand-in for a camera producer), tap audio, then finalize and run the same offline OCR/STT path.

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

// Ring = last 10s encoded in RAM. `session` keeps a spool for the JS session so
// finalize / OCR can see more than the ring. `'none'` = ring only (old frames evict).
const live = await createEmptyLiveVideoBuffer({
  ringMs: 10_000,
  retention: 'session',
});

// One callback for all live events. Filter by `type` (see table below).
const stopEvents = subscribeLiveVideoBufferEvents(live, (e) => {
  if (e.type === 'packetsAppended') console.log('edge', e.liveEdgeUs, e.totalFramesWritten);
  if (e.type === 'spoolOverflow') console.warn('spool capped');
  if (e.type === 'spoolError') console.warn('spool I/O');
  if (e.type === 'finished') console.log('finalized', e.frameCount);
});

// File → live (FFmpeg). Default pacing is `asFast`. `realtime` sleeps to wall-clock.
// `includeAudio: true` (default) keeps the audio track for preview + live tap.
// Resolves with a fresh LiveVideoBufferInfo when ingest finishes.
const ingested = await ingestFileToLiveVideoBuffer(
  { kind: 'fs', path: '/tmp/clip.mp4' },
  live,
  {
    pacing: 'asFast',
    includeAudio: true,
  }
);

// Re-query while recording if you need a later snapshot than `ingested`.
const recordingInfo = await getPipelineVideoBufferInfo(live);
const keys = await getVideoKeyframeTimes(
  live,
  {
    fromUs: recordingInfo.seekableStartUs ?? 0,
    toUs: recordingInfo.seekableEndUs ?? recordingInfo.liveEdgeUs ?? 0,
  },
  64
);

// Live PCM tap → live AudioBuffer (streaming STT). Needs FFmpeg. Recording only.
const tap = await createLiveAudioBufferFromLiveVideo(live, { targetSampleRateHz: 16000 });
// pass tap.audio into streaming STT; call tap.stop() when the tap should end

// Seal the session. After this, offline image/audio/export APIs accept `finished`.
const finished = await finalizeLiveVideoBuffer(live);
stopEvents();
await tap.stop();

const images = await createOfflineImageBufferFromVideo(finished, {
  sampling: 'keyframes',
  maxSide: 1280,
});
const extract = await createOfflineAudioBufferFromVideo(finished, {
  targetSampleRateHz: 16000,
});

await releasePipelineVideoBuffer(finished);
await releasePipelineImageBuffer(images);
await releasePipelineAudioBuffer(extract.audio);
await releasePipelineAudioBuffer(tap.audio);
```

Pattern: **create empty → subscribe → ingest/produce → (optional live audio/preview) → finalize → offline APIs → release**.

---

## API reference

All signatures below are exported from `react-native-sherpa-onnx/videobuffer`. Live arguments accept `LiveVideoBufferIdSource` (ref, recording/finished handle, or string) unless noted.

Ref-first usage is recommended. Malformed ids reject early with `VIDEO_INVALID_ARGUMENT`.

Tables under each function are labeled **Parameters** (arguments), **`options`** (fields of the options object), or **Returns** (resolved value).

### General

#### `getPipelineVideoBufferInfo(buffer)`

```ts
function getPipelineVideoBufferInfo(
  buffer: PipelineVideoBufferIdSource
): Promise<PipelineVideoBufferInfo>;
```

```ts
const info = await getPipelineVideoBufferInfo(live);
// info ≈ {
//   bufferId: 'vid_live_4e21…',
//   kind: 'liveVideoBuffer',
//   state: 'recording',
//   frameCount: 120,
//   totalFramesWritten: 180,
//   ringEvictedFrames: 60,
//   hasActiveSpool: true,
//   liveEdgeUs: 5_999_000,
//   seekableStartUs: 2_000_000,
//   seekableEndUs: 5_999_000,
//   audio: {
//     codec: 'aac',
//     decodable: true,
//     sampleRate: 48000,
//     channels: 2,
//     startUs: 0,
//     durationUs: 6_000_000,
//   },
// }
```

For live buffers, `ref.info` from create/finalize is a snapshot — see [`info` lifecycle](#info-lifecycle-live-buffers).

**Returns** (`LiveVideoBufferInfo`)

| Field | Meaning |
| --- | --- |
| `kind` / `state` | `'liveVideoBuffer'` / `'recording'` \| `'finished'`. |
| `frameCount` | Frames currently indexed in the **window** (ring + spool). |
| `totalFramesWritten` | Session total, including evicted prefix. |
| `ringEvictedFrames` | Frames that left the RAM ring. |
| `hasActiveSpool` | `true` when retention is not `'none'`. |
| `liveEdgeUs` | Where the latest video frame ends: its PTS plus one frame interval (the shortest step among the latest frames, at most the nominal one). A gap in the picture or B-frame order does not move it past the latest frame. `seekableEndUs` is the same while the ring holds the latest frame. After finalize it is the buffer's one end: the preview's duration, `seekableEndUs`, an export's end and frame sampling to the end all use it. |
| `seekableStartUs` / `seekableEndUs` | Currently seekable window (µs). |
| `audio` | Same shape as offline; `null` until the first audio packet. `startUs` / `durationUs` run from the first real sample (after the encoder priming the container declares) to the end of the newest audio packet, so a finished buffer reports the audio its file does: a clip whose sound and picture end together ends its audio at `liveEdgeUs`; sound that ends earlier keeps its earlier end, and sound that goes on after the picture keeps its later end. A buffer that dropped its first audio (a ring-only or `maxDuration` buffer) reports the audio it still holds: `startUs` is then the start of its oldest audio packet, where the [tap](#createliveaudiobufferfromlivevideolive-options) and the offline extract start too. |

#### `getVideoKeyframeTimes(buffer, range, maxCount?)`

```ts
function getVideoKeyframeTimes(
  buffer: PipelineVideoBufferIdSource,
  range: { fromUs: number; toUs: number },
  maxCount?: number
): Promise<number[]>;
```

```ts
const ptsUs = await getVideoKeyframeTimes(live, { fromUs: 0, toUs: info.liveEdgeUs ?? 0 }, 64);
// ptsUs ≈ [2_000_000, 2_500_000, 3_000_000, 3_500_000]  // µs in the current window
```

Keys in `[fromUs, toUs]` of the **currently seekable** range, capped by `maxCount` (default `64`). After finalize, the window is the finished session (subject to retention).

#### `releasePipelineVideoBuffer(buffer)`

```ts
function releasePipelineVideoBuffer(buffer: PipelineVideoBufferIdSource): Promise<void>;
```

```ts
await releasePipelineVideoBuffer(live);
```

Stops ingest, drops the ring/spool, invalidates the id. Unsubscribe events first. Release preview players before the buffer ([videopreview.md](videopreview.md)).

### Live buffer

#### `createEmptyLiveVideoBuffer(options?)`

```ts
function createEmptyLiveVideoBuffer(
  options?: CreateEmptyLiveVideoBufferOptions
): Promise<LiveVideoBufferRef>;
```

```ts
const live = await createEmptyLiveVideoBuffer({ ringMs: 10_000, retention: 'session' });
// live ≈ {
//   bufferId: 'vid_live_4e21…',
//   unsubscribeEvents: () => {},
//   info: {
//     bufferId: 'vid_live_4e21…',
//     kind: 'liveVideoBuffer',
//     state: 'recording',
//     frameCount: 0,
//     totalFramesWritten: 0,
//     ringEvictedFrames: 0,
//     hasActiveSpool: true,
//     audio: null,
//   },
// }
```

Creates `state: 'recording'` with no packets yet. A native camera/producer or `ingestFileToLiveVideoBuffer` appends afterwards.

**`options`** (`CreateEmptyLiveVideoBufferOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `ringMs` | `10000` | Milliseconds of **encoded** video kept in the RAM ring. Smaller → less RAM, more `VIDEO_FRAME_EVICTED` if retention does not spool. |
| `retention: 'session'` | default | Spool for the JS session so finalize / OCR can see more than the ring. |
| `retention: 'none'` | — | Ring only. Old PTS decode → `VIDEO_FRAME_EVICTED`. Lowest disk. |
| `retention: { mode: 'maxDuration', maxMs }` | — | Spool keeps the newest `maxMs` (`> 0`, else `VIDEO_INVALID_ARGUMENT`). Older data is deleted while recording in whole pieces that start on a keyframe and are a quarter of `maxMs` long, or one keyframe interval if that is longer; the spool holds up to `maxMs` plus one such piece (with a 2 s cap (`maxMs: 2000`) and a keyframe each second: 2 s to 3 s). Each deletion → event `spoolOverflow`; `seekableStartUs` moves forward, and an older PTS → `VIDEO_FRAME_EVICTED`. |
| `retention: { mode: 'path', directory }` | — | Spool files under `directory`. |

Decoder budgets and policies live in [`configureCodecs`](./codecs.md) (preview = `display`, OCR/export after finalize = `cpu`). See the [offline](videobuffer-offline.md) page.

#### `ingestFileToLiveVideoBuffer(source, live, options?)`

```ts
function ingestFileToLiveVideoBuffer(
  source: FileSource,
  live: LiveVideoBufferIdSource,
  options?: IngestFileToLiveOptions
): Promise<LiveVideoBufferInfo>;
```

```ts
const info = await ingestFileToLiveVideoBuffer(
  { kind: 'fs', path: '/tmp/clip.mp4' },
  live,
  { pacing: 'realtime' }
);
// info ≈ {
//   bufferId: 'vid_live_4e21…',
//   kind: 'liveVideoBuffer',
//   state: 'recording',
//   frameCount: 300,
//   totalFramesWritten: 300,
//   ringEvictedFrames: 0,
//   hasActiveSpool: true,
//   liveEdgeUs: 9_966_667,
//   seekableStartUs: 0,
//   seekableEndUs: 10_000_000,
//   audio: {
//     codec: 'aac',
//     decodable: true,
//     sampleRate: 48000,
//     channels: 2,
//     startUs: 0,
//     durationUs: 10_000_000,
//   },
// }
```

`source` is a `FileSource` (see [fileio.md](fileio.md)). Same resolver as [`createOfflineVideoBufferFromFile`](videobuffer-offline.md#createofflinevideobufferfromfilesource). Needs FFmpeg. Resolves with a fresh `LiveVideoBufferInfo` when ingest completes. Finished / unknown buffer → `VIDEO_BUFFER_INVALID_STATE` / `VIDEO_BUFFER_NOT_FOUND`.

The ingest runs on its own worker, so other calls (`getPipelineVideoBufferInfo`, `createVideoPreviewPlayer`, `finalizeLiveVideoBuffer`, …) answer while a `realtime` ingest runs. `finalizeLiveVideoBuffer` during the ingest stops it: the packets in so far stay, and the ingest resolves with the finished info. `releaseVideoBuffer` during the ingest stops it with `VIDEO_BUFFER_NOT_FOUND`. One ingest per buffer at a time: a second one while the first runs rejects with `VIDEO_BUFFER_INVALID_STATE` (await the first).

| Kind | How the file is opened |
| --- | --- |
| `fs` / `app` (`cache`, `files`, …) / `pad` / iOS `appBundle` / iOS `securityScoped` | Direct path. |
| Android `app` + `apkAsset` | APK zip entry has no fd. Copied to `<cache>/fileio_apkasset/…` on first open; later opens are a cache hit. |
| Android `contentUri` with ParcelFileDescriptor | Opened via `/proc/self/fd/N` (seekable). |
| Android `contentUri` stream (no PFD) | Copied to `<cache>/fileio_nofd/<sha256>` on first open; later opens of the same URI are a cache hit. Unpinned copies follow the [fileio_nofd policy](fileio.md#configurefileiooptions) (default 512 MiB / 24 h). |

A string path is rejected (`VIDEO_INVALID_ARGUMENT`).

**`options`** (`IngestFileToLiveOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `pacing: 'asFast'` | default | Writes packets as fast as demux allows (tests, catch-up). |
| `pacing: 'realtime'` | — | Each packet is due when the newest frame so far is due, on the wall clock from the first: the ingest takes the clip's duration, also with B-frames (preview looks like playback). |
| `includeAudio` | `true` | When `false`, video-only; live audio tap / preview audio will be absent. When `true`, all of the file's audio goes in, also the sound after the last frame (a low frame rate, or sound longer than the picture); with `'realtime'` it comes in at its own time. |

#### `subscribeLiveVideoBufferEvents(live, onEvent)`

```ts
function subscribeLiveVideoBufferEvents(
  live: LiveVideoBufferIdSource,
  onEvent: (event: LiveVideoBufferEvent) => void
): () => void;
```

```ts
const stop = subscribeLiveVideoBufferEvents(live, (e) => console.log(e.type, e.liveEdgeUs));
// e ≈ {
//   type: 'packetsAppended',
//   liveBufferId: 'vid_live_4e21…',
//   liveEdgeUs: 333_333,
//   frameCount: 10,
//   totalFramesWritten: 10,
// }
```

Returns an unsubscribe function. Events for other live ids are ignored.

**`onEvent`** (`LiveVideoBufferEvent`)

| `event.type` | When | Fields to read |
| --- | --- | --- |
| `packetsAppended` | A frame entered the buffer (not the frames before the first keyframe) | `liveEdgeUs`, `frameCount`, `totalFramesWritten` |
| `gopCommitted` | A GOP is complete: the next keyframe arrived, or the buffer was finalized | `liveEdgeUs`, `frameCount` |
| `spoolOverflow` | A `maxDuration` spool deleted its oldest data, or the spool writer fell behind and dropped packets up to the next keyframe | `totalFramesWritten` |
| `spoolError` | Spool I/O failed | — (also expect `VIDEO_SPOOL_IO` on a later call) |
| `finished` | After a successful finalize (after the last `gopCommitted`) | `frameCount` |
| `audioTapGap` | The [audio tap](#createliveaudiobufferfromlivevideolive-options) skipped audio the buffer had dropped | `sampleIndex`, `mediaTimeUs`, `skippedUs` |

Shared on every event: `liveBufferId`. `frameCount` is the frames in the buffer's timeline, as `getPipelineVideoBufferInfo` reports it; `totalFramesWritten` also counts the frames before the first keyframe.

#### `finalizeLiveVideoBuffer(live)`

```ts
function finalizeLiveVideoBuffer(
  live: LiveVideoBufferIdSource
): Promise<LiveVideoBufferFinishedRef>;
```

```ts
const finished = await finalizeLiveVideoBuffer(live);
// finished ≈ {
//   bufferId: 'vid_live_4e21…',
//   info: {
//     bufferId: 'vid_live_4e21…',
//     kind: 'liveVideoBuffer',
//     state: 'finished',
//     frameCount: 300,
//     totalFramesWritten: 300,
//     ringEvictedFrames: 0,
//     hasActiveSpool: true,
//     liveEdgeUs: 9_966_667,
//     seekableStartUs: 0,
//     seekableEndUs: 10_000_000,
//     audio: {
//       codec: 'aac',
//       decodable: true,
//       sampleRate: 48000,
//       channels: 2,
//       startUs: 0,
//       durationUs: 10_000_000,
//     },
//   },
// }
```

Stops ingest, `state: 'finished'`. The returned ref is an `OfflineVideoBufferIdSource`: use [offline](videobuffer-offline.md) `createOfflineImageBufferFromVideo`, `createOfflineAudioBufferFromVideo`, `exportVideoFrame`, `exportVideo`, and preview.

Calling finalize twice → `VIDEO_BUFFER_INVALID_STATE`.

#### `createLiveAudioBufferFromLiveVideo(live, options?)`

```ts
function createLiveAudioBufferFromLiveVideo(
  live: LiveVideoBufferIdSource,
  options?: CreateLiveAudioBufferFromLiveVideoOptions // { targetSampleRateHz?, ringMs? }
): Promise<{ audio: LiveAudioBufferRef; mediaStartUs: number; stop(): Promise<void> }>;
```

```ts
const tap = await createLiveAudioBufferFromLiveVideo(live, { targetSampleRateHz: 16000 });
// tap ≈ {
//   audio: {
//     bufferId: 'live_7c88…',
//     unsubscribeEvents: () => {},
//     info: {
//       bufferId: 'live_7c88…',
//       kind: 'livePcmBuffer',
//       state: 'recording',
//       sampleRate: 16000,
//       channelCount: 1,
//       numSamples: 0,
//       durationUs: 0,
//       totalSamplesWritten: 0,
//       ringEvictedSamples: 0,
//       hasActiveSpool: true,
//     },
//   },
//   mediaStartUs: 0, // 5 000 000 when the ring already dropped the first 5 s
//   stop: async () => { … },
// }
```

Taps the **recording** live buffer’s audio into a [live AudioBuffer](audiobuffer-streaming.md) (streaming STT / waveform). Needs FFmpeg. Finished live → use `createOfflineAudioBufferFromVideo` instead (`VIDEO_BUFFER_INVALID_STATE` here).

**`options`**

| Field | Default | Meaning |
| --- | --- | --- |
| `targetSampleRateHz` omitted | `16000` | Resample tap to 16 kHz. |
| `targetSampleRateHz: 0` | — | Keep the clip's audio rate. |
| `targetSampleRateHz > 0` | — | Exact tap rate. |
| `ringMs` | `60000` | Ring of the tap's live AudioBuffer in RAM, in ms (its `ringMs`, as `createEmptyLiveAudioBuffer`). |

A negative or non-finite rate, or a `ringMs` that is not a finite number > 0, rejects with `VIDEO_INVALID_ARGUMENT`. A `startAt` option is rejected with `VIDEO_INVALID_ARGUMENT`.

The tap starts at the oldest audio the live buffer still holds and reads on from there: on a ring-only or `maxDuration` buffer that is later than the clip's start, and `mediaStartUs` says where. A ring-only buffer keeps, of the audio before its oldest frame, the packet that holds that frame's time and the one before it (the decoder's pre-roll); at the clip's start that is the packet with the encoder priming, so the tap of a ring that still holds the whole clip delivers the same PCM as the tap of a spooled buffer. Audio the buffer drops before the tap reads it is skipped, not filled with silence. Each skip of more than 1 ms emits an `audioTapGap` event on `subscribeLiveVideoBufferEvents`: from PCM sample `sampleIndex` on, the media time is `mediaTimeUs` (and runs on with the samples), and `skippedUs` of audio is missing before it. Sample `i` before the first gap is at `mediaStartUs + i / sampleRate × 1 000 000` (µs).

```ts
const stopEvents = subscribeLiveVideoBufferEvents(live, (e) => {
  if (e.type === 'audioTapGap') console.warn('tap gap', e.sampleIndex, e.mediaTimeUs, e.skippedUs);
});
```

**Returns**

| Field | Meaning |
| --- | --- |
| `audio` | Live AudioBuffer ref. Release with `releasePipelineAudioBuffer` after `stop()`. |
| `mediaStartUs` | Video-timeline time of PCM sample 0 (µs): the first sample of the oldest audio packet the buffer held (at the clip's start, the first sample after the encoder priming the container declares: 0 for AAC with an MP4 edit list). |
| `stop()` | Ends the tap and finalizes the live AudioBuffer. |

No audio / unsupported codec → `VIDEO_NO_AUDIO_TRACK` / `VIDEO_AUDIO_CODEC_UNSUPPORTED`. When the native tap does not start, the tap's live AudioBuffer is released before the call rejects. One tap per live buffer: a second call stops the first one's reads.

---

## Formats

File ingest uses the same container/codec table as [offline](videobuffer-offline.md#formats). Packets stay encoded; HW H.264 / HEVC is required later for preview / OCR. A native live producer (no file) still works with FFmpeg compiled out.

After **`finalizeLiveVideoBuffer`**, clip export is the same [`exportVideo`](videobuffer-offline.md) call as offline (HW transcode + FFmpeg mux). Recording live is rejected (`VIDEO_BUFFER_INVALID_STATE`).

Out of scope: public JS packet-append of VP8 / AV1; camera MIME is not a JS API.

## JS Events

Live video does **not** push pixels to JS (notify scalars only). Native emits metadata on `SherpaOnnxVideoEvent`; subscribe with `subscribeLiveVideoBufferEvents`. Events for other live ids are ignored. Call the returned function to unsubscribe.

`LiveVideoBufferRef.unsubscribeEvents` is currently a no-op (create does not attach listeners). Always keep the unsubscribe from `subscribeLiveVideoBufferEvents`.

**`onEvent`** (`LiveVideoBufferEvent`)

| `event.type` | When | Fields |
| --- | --- | --- |
| `packetsAppended` | A frame entered the ring (not the frames before the first keyframe) | `liveEdgeUs`, `frameCount`, `totalFramesWritten` |
| `gopCommitted` | A GOP is complete: the next keyframe arrived, or the buffer was finalized | `liveEdgeUs`, `frameCount` |
| `spoolOverflow` | A `maxDuration` spool deleted its oldest data, or the spool writer fell behind and dropped packets up to the next keyframe | `totalFramesWritten` |
| `spoolError` | Spool I/O failed | — (a later call may reject `VIDEO_SPOOL_IO`) |
| `finished` | After a successful `finalizeLiveVideoBuffer` (after the last `gopCommitted`) | `frameCount` |
| `audioTapGap` | The audio tap skipped audio the buffer had dropped | `sampleIndex`, `mediaTimeUs`, `skippedUs` |

Shared on every event: `liveBufferId`. `liveEdgeUs` is where the newest frame ends.

```ts
const stop = subscribeLiveVideoBufferEvents(live, (e) => {
  if (e.type === 'packetsAppended') {
    // cheap: enough for UI timing / meters (no pixel materialize on the bridge)
    console.log(e.liveEdgeUs, e.totalFramesWritten);
  }
});
// …
stop();
```

While recording, prefer these events for UI over the create-time `info` snapshot (it goes stale). After finalize, use the returned `LiveVideoBufferFinishedRef.info`.

Audio extract from a **finished** clip uses the offline `onProgress` / `signal` path — see [videobuffer-offline.md — JS Events](videobuffer-offline.md#js-events). Preview: [videopreview.md](videopreview.md) (`player.addListener`).

---

## Types and constants

Canonical TypeScript types: [`src/videobuffer/types.ts`](../src/videobuffer/types.ts).

| Name | Role |
| --- | --- |
| `LiveVideoBufferHandleRecording` / `Finished` | Branded ids (`vid_live_…`). |
| `LiveVideoBufferRef` | `{ bufferId, info }` while `recording`. |
| `LiveVideoBufferFinishedRef` | `{ bufferId, info }` after finalize; accepted by offline APIs. |
| `LiveVideoBufferIdSource` | Ref, recording/finished handle, or raw id. |
| `LiveVideoBufferInfo` | Metadata (`kind: 'liveVideoBuffer'`, `state`). |
| `VideoRetention` | `'session'` \| `'none'` \| `{ mode: 'maxDuration', maxMs }` \| `{ mode: 'path', directory }`. |
| `CreateEmptyLiveVideoBufferOptions` | `ringMs`, `retention`. |
| `IngestFileToLiveOptions` | `pacing`, `includeAudio`. |
| `LiveVideoBufferEvent` / `LiveVideoBufferEventType` | `packetsAppended` \| `gopCommitted` \| `spoolOverflow` \| `spoolError` \| `finished` \| `audioTapGap`. |
| `CreateLiveAudioBufferFromLiveVideoOptions` | `targetSampleRateHz`, `ringMs`. |

---

## Error codes

Thrown / rejected as `VIDEO_…`.

| Code | Typical cause |
| --- | --- |
| `VIDEO_INVALID_ARGUMENT` | Malformed id, bad `ringMs` / retention / pacing. |
| `VIDEO_BUFFER_NOT_FOUND` | Released or unknown id. |
| `VIDEO_BUFFER_KIND_MISMATCH` | Offline id passed to a live-only API. |
| `VIDEO_BUFFER_INVALID_STATE` | Ingest/tap on **finished**; finalize twice; offline extract on **recording**. |
| `VIDEO_FFMPEG_DISABLED` | File ingest or live audio tap with FFmpeg compiled out. |
| `VIDEO_CONTAINER_UNSUPPORTED` | Ingest container not in the v1 set. |
| `VIDEO_NO_VIDEO_TRACK` | Ingest file has no video. |
| `VIDEO_NO_AUDIO_TRACK` | Live audio tap but no audio packets. |
| `VIDEO_CODEC_UNSUPPORTED` | Video codec not H.264/HEVC/VP9. |
| `VIDEO_AUDIO_CODEC_UNSUPPORTED` | Tap/extract codec not in the SDK FFmpeg build. |
| `VIDEO_FRAME_EVICTED` | Decode of a PTS that left the ring (and was not spooled), an audio extract of a finished buffer over a range whose audio it dropped, or an `exportVideo` of a finished buffer whose `fromUs` is before `seekableStartUs` (or `toUs` at or before it). Raise `ringMs` or use `retention: 'session'` / `maxDuration`. |
| `VIDEO_SPOOL_IO` | Spool read/write failed (`retention` session/path/maxDuration). |
| `VIDEO_FILE_CORRUPT` | Ingest demux failed. |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | Process decode/RGB budget exceeded. See [offline — Budgets](videobuffer-offline.md#budgets). |

Offline extract/export codes after finalize: [videobuffer-offline.md](videobuffer-offline.md#error-codes). Preview: [videopreview.md](videopreview.md). Decoded-frame vs codec-slot caps: [offline — Budgets](videobuffer-offline.md#budgets).

---

## See also

- [Pipeline video buffers — offline](videobuffer-offline.md)
- [Video preview](videopreview.md) (`seekToLiveEdge`, display decoder budget)
- [Pipeline audio buffers — live / streaming](audiobuffer-streaming.md)
- [fileio.md](fileio.md) (`FileSource`)
- [Disabling FFmpeg](disable-ffmpeg.md)

---

<details>
<summary>Use case examples</summary>

**Live preview while ingesting in realtime**

```ts
const live = await createEmptyLiveVideoBuffer({ retention: 'session' });
const player = await createVideoPreviewPlayer(live, { audio: { source: 'track' } });
await player.play();
await ingestFileToLiveVideoBuffer(
  { kind: 'fs', path: '/tmp/clip.mp4' },
  live,
  { pacing: 'realtime' }
);
await player.seekToLiveEdge();
```

**Keep only the last 30 seconds**

```ts
const live = await createEmptyLiveVideoBuffer({
  ringMs: 8_000,
  retention: { mode: 'maxDuration', maxMs: 30_000 },
});
```

**Streaming STT from a recording take**

```ts
const live = await createEmptyLiveVideoBuffer();
await ingestFileToLiveVideoBuffer(
  { kind: 'fs', path: '/tmp/clip.mp4' },
  live,
  { pacing: 'realtime', includeAudio: true }
);
const tap = await createLiveAudioBufferFromLiveVideo(live, { targetSampleRateHz: 16000 });
// pass tap.audio into streaming STT (see audiobuffer-streaming.md)
await tap.stop();
```

</details>

---

## Native crash diagnostics

If the process dies in native code (TOCTOU, use-after-release), capture a tombstone / logcat crash dump and include it with the buffer ids and the API sequence (create → ingest/events → finalize/release).
