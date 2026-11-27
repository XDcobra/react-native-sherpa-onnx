# Pipeline video buffers — offline (`videobuffer`)

## Introduction

**Immutable offline clips:** one file-backed video (index + on-demand HW decode). Used as input for **batch** OCR (via ImageBuffer), STT (via AudioBuffer), frame export, and [Video preview](videopreview.md).

**Import path:** `react-native-sherpa-onnx/videobuffer`

For rolling ingest (`recording` → `finished`), see [Pipeline video buffers — live / streaming](videobuffer-streaming.md). A **finished** live buffer is accepted by the offline APIs on this page.

| Constraint | Effect on API use |
| --- | --- |
| **Decode / encode tiers** | Pixels use the shared codec layer ([codecs.md](codecs.md)). Default policy `preferHardware` (platform HW, then platform SW, then opt-in bundled FFmpeg). Strict `hardware` fails when no HW session is usable. Opening the file still succeeds without a decoder. |
| **FFmpeg required to open a file** | `probeVideoFileDuration`, `probeVideoFileContainer`, `createOfflineVideoBufferFromFile`, and `exportVideo` (mux) reject with `VIDEO_FFMPEG_DISABLED` when FFmpeg is compiled out. JS probe wrappers return `null`. See [disable-ffmpeg.md](disable-ffmpeg.md). |
| **Time axis** | Video times are **microseconds** (`ptsUs`, `fromUs` / `toUs`, `timesUs`, `seekableStartUs`), audio extract and OCR spans included (`TextSpatialSpan.ptsUs` is the frame’s `source.ptsUs`). |
| **Resource budgets** | Two caps: **decoded-frame RAM** (auto from device RAM) and **codec slots** (`configureCodecs`, 1–4). See [Budgets](#budgets). |

---

## Concepts

| Kind | Id prefix | State | Typical use |
| --- | --- | --- | --- |
| **[Offline buffer](videobuffer-offline.md)** | `vid_off_<uuid>` | `immutable` | Batch OCR/STT, frame export, preview of a completed take. |
| **[Live buffer](videobuffer-streaming.md)** | `vid_live_<uuid>` | `recording` → `finished` | Camera / file ingest, live preview, then **finalize** and reuse as offline. |

**Offline and live work together:** both use **stable buffer ids**. Pass a **finished** live ref (`LiveVideoBufferFinishedRef`) into `createOfflineImageBufferFromVideo` / `createOfflineAudioBufferFromVideo` / `exportVideoFrame` / `exportVideo` / preview. While `recording`, use the [live](videobuffer-streaming.md) APIs.

**Why this is fast:** apps pass **ids**; frames and PCM stay native. Decode happens on demand, not as a full RGB dump through the JS bridge.

---

## Quick start

Typical batch job: open a clip, inspect it, sample frames for OCR, export one still, extract audio for STT, then release.

```ts
import {
  createOfflineAudioBufferFromVideo,
  createOfflineImageBufferFromVideo,
  createOfflineVideoBufferFromFile,
  exportVideo,
  exportVideoFrame,
  getPipelineVideoBufferInfo,
  getVideoKeyframeTimes,
  probeVideoFileContainer,
  probeVideoFileDuration,
  releasePipelineVideoBuffer,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  getOfflineImageBufferFrameInfo,
  releasePipelineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import { releasePipelineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';

// Shared codec budgets (1–4). See [codecs.md](./codecs.md).
import { configureCodecs } from 'react-native-sherpa-onnx/codec';
await configureCodecs({ budgets: { hwVideoDecode: 1, hwVideoDisplay: 1 } });

const source = { kind: 'fs' as const, path: '/tmp/clip.mp4' };
// Cheap sniff: duration + container/codec from file bytes. No VideoBuffer, no pixel decode.
const duration = await probeVideoFileDuration(source);
const container = await probeVideoFileContainer(source);
console.log(duration?.durationUs, container?.inputFormatName, container?.codecName);

// Open a FileSource. Needs FFmpeg. Pixels are not decoded yet.
const video = await createOfflineVideoBufferFromFile(source);

// Fresh native metadata. Offline clips are immutable; `video.info` from create is enough,
// but this is the same call you use for live buffers.
const info = await getPipelineVideoBufferInfo(video);
console.log(info.kind, info.frameCount, info.audio?.codec, info.audio?.decodable);

const fromUs = info.seekableStartUs ?? 0;
const toUs = info.seekableEndUs ?? fromUs;
// Keyframe PTS list (µs) in [fromUs, toUs], capped by maxCount (default 64).
const keys = await getVideoKeyframeTimes(video, { fromUs, toUs }, 256);

// Sample ~2 fps into an ImageBuffer (longest edge capped). Returns an id, not a full ref.
const images = await createOfflineImageBufferFromVideo(video, {
  sampling: 'fps',
  fps: 2,
  maxSide: 1280,
});
const frame0 = await getOfflineImageBufferFrameInfo(images, 0);
console.log(frame0.source?.ptsUs, frame0.source?.frameIndex); // OCR spans get ptsUs from this

// One JPEG at a chosen PTS (first keyframe, or 0). Destination is FileDestination (fileio).
const still = await exportVideoFrame(
  video,
  keys[0] ?? fromUs,
  { kind: 'fs', path: '/tmp/frame.jpg' },
  { format: 'jpeg', maxSide: 1280, quality: 90 }
);

// Audio → AudioBuffer. Default 16 kHz; `0` keeps the source rate. Optional range + cancel.
const controller = new AbortController();
const extract = await createOfflineAudioBufferFromVideo(video, {
  targetSampleRateHz: 16000,
  fromUs: 0,
  toUs: toUs - fromUs,
  onProgress: (e) => console.log(e.percent, e.decodedUs),
  signal: controller.signal,
});
console.log(extract.mediaStartUs, extract.sourceCodec, extract.audio.info.sampleRate);
// pass extract.audio into offline STT / enhancement

// Whole-clip HW transcode to a FileDestination. Always re-encodes (no packet-copy remux).
const clip = await exportVideo(
  video,
  { kind: 'fs', path: '/tmp/clip.webm' },
  'webm',
  { codec: 'h264', bitrate: 2_000_000, maxSide: 1280 }
);
console.log(clip.path);

await releasePipelineVideoBuffer(video);
await releasePipelineImageBuffer(images);
await releasePipelineAudioBuffer(extract.audio);
```

Pattern: **open once → pass the ref/id into OCR / STT / export / preview → release**.

---

## API reference

All signatures below are exported from `react-native-sherpa-onnx/videobuffer`. Buffer arguments accept `OfflineVideoBufferIdSource` (ref, handle, finished live ref/handle, or string) unless noted.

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
const info = await getPipelineVideoBufferInfo(video);
// info ≈ {
//   bufferId: 'vid_off_8f3a…',
//   kind: 'offlineVideoBuffer',
//   state: 'immutable',
//   frameCount: 300,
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

Works for **live** buffers too (`kind: 'liveVideoBuffer'`). For a recording live buffer, `ref.info` from create is only a snapshot — see [info lifecycle](videobuffer-streaming.md#info-lifecycle-live-buffers).

**Returns** (`OfflineVideoBufferInfo`)

| Field | Meaning |
| --- | --- |
| `kind` / `state` | `'offlineVideoBuffer'` / `'immutable'`. |
| `frameCount` | Indexed presentation frames. |
| `seekableStartUs` / `seekableEndUs` | Inclusive seek window (µs). Use these for `getVideoKeyframeTimes` and `timesUs`. |
| `audio` | `null` if no track. Otherwise codec, rate, channels, `decodable`. Missing audio is not an error. |

**Returns** `audio` (`VideoAudioTrackInfo | null`)

| Field | Meaning |
| --- | --- |
| `codec` | Container codec name (`aac`, `opus`, `ac3`, …). |
| `decodable` | `false` → extract / preview audio will fail (`VIDEO_AUDIO_CODEC_UNSUPPORTED`). Typical for AC-3, DTS, ALAC. |
| `sampleRate` / `channels` | Source track. |
| `startUs` / `durationUs` | Track timing on the video timeline (µs): from the first real sample (after the encoder priming, see [`mediaStartUs`](#createofflineaudiobufferfromvideovideo-options)) to the end the container declares. |

#### `getVideoKeyframeTimes(buffer, range, maxCount?)`

```ts
function getVideoKeyframeTimes(
  buffer: PipelineVideoBufferIdSource,
  range: { fromUs: number; toUs: number },
  maxCount?: number
): Promise<number[]>;
```

```ts
const ptsUs = await getVideoKeyframeTimes(video, { fromUs: 0, toUs: 10_000_000 }, 256);
// ptsUs ≈ [0, 500_000, 1_000_000, 1_500_000, 2_000_000]  // µs, ascending, ≤ maxCount
```

PTS of keyframes in **microseconds**, ascending, clipped to `[fromUs, toUs]`.

**Parameters**

| Argument | Default | Meaning |
| --- | --- | --- |
| `range.fromUs` / `range.toUs` | required | Inclusive window. Outside the seekable range yields fewer / no keys. |
| `maxCount` | `64` | Hard cap. Raise it for long clips if you need a denser key list (scrub, `sampling: 'times'`). |

#### `releasePipelineVideoBuffer(buffer)`

```ts
function releasePipelineVideoBuffer(buffer: PipelineVideoBufferIdSource): Promise<void>;
```

```ts
await releasePipelineVideoBuffer(video);
```

Invalidates the id. Preview players attached to this buffer must be released first (see [videopreview.md](videopreview.md)).

#### `configureCodecs(options?)`

```ts
import { configureCodecs, subscribeCodecEvents } from 'react-native-sherpa-onnx/codec';

await configureCodecs({
  video: { decode: 'preferHardware', encode: 'preferHardware' },
  budgets: { hwVideoDecode: 2, hwVideoDisplay: 1 },
});
subscribeCodecEvents((e) => {
  if (e.type === 'slotFreed') {
    // retry a failed export / decode
  }
});
```

Use [`configureCodecs`](./codecs.md) for policies and budgets. Default policy is **`preferHardware`**. Per-buffer / per-call override: `decodePolicy` / `encodePolicy`.

### Offline buffer

#### `probeVideoFileDuration(source)`

```ts
function probeVideoFileDuration(
  source: FileSource
): Promise<VideoFileDurationProbe | null>;
```

```ts
const probe = await probeVideoFileDuration({ kind: 'fs', path: '/tmp/clip.mp4' });
// probe ≈ { durationUs: 8_000_000, isExact: true }
```

Duration from container metadata only (no sample index, no `vid_off_`, no HW decode). Returns `null` on failure (wrapper swallows native `VIDEO_*` rejections). `isExact` is `true` for stream/format duration; `false` when estimated from frame count or bitrate × file size.

#### `probeVideoFileContainer(source)`

```ts
function probeVideoFileContainer(
  source: FileSource
): Promise<VideoFileContainerProbe | null>;
```

```ts
const probe = await probeVideoFileContainer({ kind: 'fs', path: '/tmp/clip.webm' });
// probe ≈ { inputFormatName: 'matroska,webm', codecName: 'vp9', codedWidth: 16, codedHeight: 16 }
```

Content sniff only (extension is not used as a demuxer hint). Compare `inputFormatName` / `codecName` to a filename extension **in your app** — the SDK does not. VP9 WebM reports `codecName: 'vp9'` here and **opens** as a normal buffer. Other codecs (VP8, AV1, …) still return metadata here; `createOfflineVideoBufferFromFile` rejects them with `VIDEO_CODEC_UNSUPPORTED`.

| Field | Meaning |
| --- | --- |
| `inputFormatName` | FFmpeg `iformat->name`, e.g. `mov,mp4,…` / `matroska,webm`. |
| `codecName` | Primary **video** codec short name (`h264`, `hevc`, `vp9`, …). |
| `codedWidth` / `codedHeight` | Coded frame size from the video stream. |
| `audioCodecName` | Present when a primary audio track exists (`aac`, `opus`, …). |
| `displayWidth` / `displayHeight` / `rotation` / `color` | The upright size, the clockwise rotation and the declared colour, as `probeVideo` returns them. |

A string path is rejected (`VIDEO_INVALID_ARGUMENT`). Same `FileSource` resolver as open (including `fileio_nofd` copy + unpin when the call returns).

#### `probeVideo(source)`

```ts
function probeVideo(source: FileSource): Promise<VideoProbe>;
```

```ts
const p = await probeVideo({ kind: 'fs', path: '/tmp/portrait.mov' });
// p ≈ { displayWidth: 1080, displayHeight: 1920, rotation: 90,
//       colour: { primaries: 1, transfer: 1, matrix: 1, range: 1,
//                 curve: 'sdr', bitDepth: 8 },
//       codedWidth: 1920, codedHeight: 1080 }
```

What a player sees of the file, without opening a buffer: the **upright** size (the coded size with the rotation applied), the clockwise `rotation` (0, 90, 180 or 270) and the colour description the file declares (ITU-T H.273 codes, `range` 0 unspecified / 1 limited / 2 full; without a `colr` box the H.264 / HEVC VUI). `color` also says how the compositor reads the clip (`curve`: `sdr`, `hlg`, `pq`, `appleLog`, `log` or `unknown`), its `bitDepth`, a Dolby Vision configuration (`dolbyVision: { profile, level, compatibility }`) and the static HDR metadata (`masteringDisplay`, `contentLight`, from the container, the HEVC configuration or the first frame's SEI); see [Colour: HDR, Log and LUTs](#colour-hdr-log-and-luts). Use it to choose a canvas before the clip is opened. The rotation is the one the export applies. Unlike `probeVideoFileContainer` it rejects on failure (`VIDEO_CONTAINER_UNSUPPORTED`, `VIDEO_NO_VIDEO_TRACK`, `VIDEO_FILE_CORRUPT`).

#### `getExportOutputSize(video, options?)`

```ts
function getExportOutputSize(
  video: OfflineVideoBufferIdSource,
  options?: { maxSide?: number; canvas?: ExportVideoCanvas }
): Promise<{ width: number; height: number }>;
```

The size of the file `exportVideo` makes with the same `maxSide` and `canvas` (and the size of a still or thumbnail at that `maxSide`): the canvas, or the clip's upright size without one, scaled so that its longest side is at most `maxSide` (truncating, never enlarged), each side at least 2 and even. It is the native function the export's encoder is configured with, so it matches `ffprobe` of the file; compare it with the result's `report.width` / `report.height` in your own checks. It does not ask the encoders: an encoder has its own size limits (a software HEVC encoder may take no more than 512 pixels per side), and an export larger than every encoder of `codec` takes fails with `VIDEO_ENCODER_UNAVAILABLE`, its message naming the limit (`unsupported-stream: <encoder> max-width 640>512`); with `keepHdr` the same is `VIDEO_HDR_EXPORT_UNSUPPORTED`. Lower `maxSide` or choose `h264`.

#### `createOfflineVideoBufferFromFile(source)`

```ts
function createOfflineVideoBufferFromFile(
  source: FileSource
): Promise<OfflineVideoBufferRef>;
```

```ts
const video = await createOfflineVideoBufferFromFile({
  kind: 'fs',
  path: '/tmp/clip.mp4',
});
// video ≈ {
//   bufferId: 'vid_off_8f3a…',
//   info: {
//     bufferId: 'vid_off_8f3a…',
//     kind: 'offlineVideoBuffer',
//     state: 'immutable',
//     frameCount: 300,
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

`source` is a `FileSource` (see [fileio.md](fileio.md)). Same resolver as audio/image/pdf. Needs FFmpeg. Does not decode pixels at create time.

| Kind | How the file is opened |
| --- | --- |
| `fs` / `app` (`cache`, `files`, …) / `pad` / iOS `appBundle` / iOS `securityScoped` | Direct path. |
| Android `app` + `apkAsset` | APK zip entry has no fd. Copied to `<cache>/fileio_apkasset/…` on first open; later opens are a cache hit. |
| Android `contentUri` with ParcelFileDescriptor | Opened via `/proc/self/fd/N` (seekable). |
| Android `contentUri` stream (no PFD) | Copied to `<cache>/fileio_nofd/<sha256>` on first open; later opens of the same URI are a cache hit. Unpinned copies follow the [fileio_nofd policy](fileio.md#configurefileiooptions) (default 512 MiB / 24 h). |

A string path is rejected (`VIDEO_INVALID_ARGUMENT`).

**Returns** (`OfflineVideoBufferRef`)

| Field | Meaning |
| --- | --- |
| `bufferId` | Branded id (`vid_off_…`). Pass the **ref** into other APIs. |
| `info` | Creation snapshot (`kind`, `frameCount`, seekable window, `audio`). Same shape as `getPipelineVideoBufferInfo`. |

#### `createOfflineImageBufferFromVideo(video, options?)`

```ts
function createOfflineImageBufferFromVideo(
  video: OfflineVideoBufferIdSource,
  options?: CreateOfflineImageBufferFromVideoOptions
): Promise<OfflineImageBufferRef>;
```

```ts
const images = await createOfflineImageBufferFromVideo(video, { sampling: 'fps', fps: 2, maxSide: 1280 });
// images ≈ { bufferId: 'img_off_1c2d…', info: { kind: 'offlineImageBuffer', frameCount: 20, … } }
```

Copies sampled frames into an [offline ImageBuffer](imagebuffer-offline.md). Pass `images` (an `OfflineImageBufferRef`) to OCR / `getOfflineImageBufferFrameInfo`. Each frame may include `source: { videoBufferId, ptsUs, frameIndex }` — OCR fills `TextSpatialSpan.ptsUs` from that PTS. Accepts **offline** and **finished live**. Recording live → `VIDEO_BUFFER_INVALID_STATE`. Slot full → `VIDEO_DECODER_BUSY`. No usable decoder → `VIDEO_DECODER_UNAVAILABLE`. RGB copy over budget → `VIDEO_MEMORY_BUDGET_EXCEEDED`.

Release with `releasePipelineImageBuffer` from `react-native-sherpa-onnx/imagebuffer`.

**`options.sampling`** (`CreateOfflineImageBufferFromVideoOptions`)

| Value | Extra fields | Frames taken |
| --- | --- | --- |
| `'all'` (default) | — | Every decoded frame. |
| `'keyframes'` | — | Keyframes only. |
| `'fps'` | `fps` (required) | ~`fps` frames per second of **video time**. |
| `'uniform'` | `uniformCount` (required) | `uniformCount` frames spread across the duration. |
| `'times'` | `timesUs` (required) | Nearest frame at each PTS (µs). |

**`options`** (`CreateOfflineImageBufferFromVideoOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `maxSide` | no cap (`0`) | Longest edge of the RGB copy; use to bound OCR / RAM. |
| `onProgress` | — | `{ percent, completed, total, ptsUs }`. |
| `signal` | — | Abort → `VIDEO_CANCELLED`. |

#### `exportVideoFrame(video, ptsUs, destination, options?)`

```ts
function exportVideoFrame(
  video: OfflineVideoBufferIdSource,
  ptsUs: number,
  destination: FileDestination,
  options?: ExportVideoFrameOptions
): Promise<ResolvedFileRef>;
```

```ts
const file = await exportVideoFrame(video, 0, { kind: 'fs', path: '/tmp/frame.jpg' }, { format: 'jpeg' });
// file ≈ { kind: 'fs', path: '/tmp/frame.jpg' }
```

Renders the frame at `ptsUs` on the GPU compositor and writes it via [fileio](fileio.md). Accepts **offline** and **finished live**.

- **Without a composition**, `ptsUs` is a time of the clip and the still is its nearest frame (the midpoint rule), upright (display rotation and mirror applied) and at `maxSide`. `ptsUs` outside the clip → `VIDEO_FRAME_OUT_OF_RANGE`.
- **With a composition** (`segments` or `fromUs` / `toUs`, `overlays`), `ptsUs` is a time on its **output** timeline and the still is the frame an `exportVideo` of the same options shows there: a blank is black, overlays and texts are drawn on top. Outside the output → `VIDEO_FRAME_OUT_OF_RANGE`.

```ts
// The frame at 1.2 s of the cut, with its caption.
const still = await exportVideoFrame(video, 1_200_000, { kind: 'fs', path: '/tmp/still.png' }, {
  format: 'png',
  segments: [{ fromUs: 20_000_000, toUs: 30_000_000 }, { blankUs: 2_000_000 }],
  overlays: [{ image: caption, fromUs: 1_000_000, toUs: 3_500_000, x: 0.1, y: 0.8, w: 0.8, h: 0.12 }],
});
```

Slot full → `VIDEO_DECODER_BUSY`. No usable decoder → `VIDEO_DECODER_UNAVAILABLE`. No GPU → `VIDEO_GPU_UNAVAILABLE`. For ML input frames use `createOfflineImageBufferFromVideo`, which stays on the CPU.

**`options`** (`ExportVideoFrameOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `format` | `'jpeg'` | `'jpeg'` \| `'png'` \| `'webp'` \| `'heic'`. WebP/HEIC follow [imagebuffer-offline.md](imagebuffer-offline.md) encode rules. |
| `quality` | encoder default | JPEG/WebP/HEIC quality. |
| `maxSide` | no cap | Longest side of the still; it is rendered at that size. |
| `segments`, `fromUs` / `toUs`, `overlays`, `texts`, `layers` | — | The composition, as for `exportVideo`; `ptsUs` is then an output time. |
| `canvas`, `fit`, `crop` | — | The canvas and framing, as for `exportVideo` (see **Canvas and framing**); the still has the canvas size (`maxSide` applies). |
| `colorOverride`, `lut` | — | The looks, as for `exportVideo` (see [Colour](#colour-hdr-log-and-luts)); a still is SDR. |
| `decodePolicy` | `preferHardware` | Decoder cascade, as for `exportVideo`. |
| `encodePolicy` | `preferHardware` | Same cascade as `exportOfflineImageBufferFrame`. |

When the GPU refuses the work (iOS with the app in the background) the call fails with `VIDEO_GPU_UNAVAILABLE` instead of returning an empty picture; render it again once the app is active. The same holds for `renderVideoThumbnails`.

#### `renderVideoThumbnails(video, timesUs, options?)`

```ts
function renderVideoThumbnails(
  video: OfflineVideoBufferIdSource,
  timesUs: number[],
  options?: RenderVideoThumbnailsOptions
): Promise<RenderVideoThumbnailsResult>;
```

```ts
const strip = await renderVideoThumbnails(video, [0, 2_000_000, 4_000_000, 6_000_000], { maxSide: 120 });
// strip.image: one offline image buffer, frame i = the thumbnail of timesUs[i]
// <OfflineImageBufferFrameView buffer={strip.image} frameIndex={i} />
await releasePipelineImageBuffer(strip.image);
```

Timeline thumbnails from the GPU compositor: the frames an export of the same composition shows at those times (the rule of `exportVideoFrame`), rendered at `maxSide` and kept native in one image buffer. One decode session serves the whole batch; ask for the times in playback order so the decoder reads forward. Without a composition the times are clip times. `frames[i]` gives the output frame's time and the source frame it shows (`sourceFrameIndex` -1 for a blank); `renderMs` is the batch's wall time. Overlays and texts are not drawn on thumbnails. A time outside the clip / composition → `VIDEO_FRAME_OUT_OF_RANGE`; no GPU → `VIDEO_GPU_UNAVAILABLE`; slot full → `VIDEO_DECODER_BUSY` at once, without waiting (a low-RAM device has one software decode slot: thumbnails of a clip only FFmpeg decodes fail while a preview of it holds that decoder; the preview keeps its slot so that it plays on). Render the strip before the preview opens, or again once it is paused or released.

| Field | Default | Meaning |
| --- | --- | --- |
| `maxSide` | `160` | Longest side of each thumbnail; `0` renders at the export's size. |
| `segments`, `fromUs` / `toUs` | — | The composition, as for `exportVideo`; the times are then output times. |
| `canvas`, `fit`, `crop` | — | The canvas and framing, as for `exportVideo`; a thumbnail has the canvas aspect at `maxSide`, its blur scaled with it. |
| `layers` | — | The layers, as for `exportVideo`. |
| `colorOverride`, `lut` | — | The looks, as for `exportVideo`. |
| `decodePolicy` | `preferHardware` | Decoder cascade, as for `exportVideo`. |

#### `exportVideo(video, output, format, options?)`

```ts
function exportVideo(
  video: OfflineVideoBufferIdSource,
  output: FileDestination,
  format: 'mp4' | 'mov' | 'mkv' | 'webm',
  options?: ExportVideoOptions
): Promise<ExportVideoResult>;
```

```ts
const file = await exportVideo(video, { kind: 'fs', path: '/tmp/out.mp4' }, 'mp4');
// file ≈ { kind: 'fs', path: '/tmp/out.mp4' }
```

Renders the picture on the GPU compositor and encodes it (decoder → GPU → MediaCodec / VideoToolbox / libvpx → FFmpeg mux). Accepts **offline** and **finished live**. No usable GPU (GLES 3.0 on Android, Metal on iOS) → `VIDEO_GPU_UNAVAILABLE`; there is no CPU fallback. Recording live → `VIDEO_BUFFER_INVALID_STATE`. The buffer is not mutated. Always transcodes (no packet-copy remux). FFmpeg compiled out → `VIDEO_FFMPEG_DISABLED` (mux only; encode stays HW).

The file's timeline starts at 0. It is built from **segments** of the clip and **blanks** (gaps of black picture), can take its **sound from an AudioBuffer or a mix plan**, and can have **overlay images** blended into the picture (burned-in captions):

```ts
const file = await exportVideo(video, { kind: 'fs', path: '/tmp/cut.mp4' }, 'mp4', {
  // 0:20–0:30, 2 s of black, then 0:00–0:05 of the clip: 17 s of output.
  segments: [
    { fromUs: 20_000_000, toUs: 30_000_000 },
    { blankUs: 2_000_000 },
    { fromUs: 0, toUs: 5_000_000 },
  ],
  // Sound for the whole output (sample 0 = output time 0): an AudioBuffer,
  // or a mix plan / mixer (react-native-sherpa-onnx/audiomix).
  audio: { source: 'buffer', buffer: mixed },
  // A caption image over the bottom of the frame from 1.0 s to 3.5 s of the output.
  overlays: [
    { image: { kind: 'fs', path: '/tmp/caption-1.png' }, fromUs: 1_000_000, toUs: 3_500_000, x: 0.1, y: 0.8, w: 0.8, h: 0.12 },
  ],
  onProgress: (e) => console.log(e.phase, e.percent),
});
```

```mermaid
flowchart LR
  V[VideoBuffer] -->|decoded ahead| G[GPU frame<br/>SurfaceTexture / pixel buffer / upload]
  P[segments, blanks, overlays] --> S[Scene per output frame]
  G --> R[GPU compositor:<br/>rotate, scale, overlays, black]
  S --> R
  R -->|encoder Surface / pool / readback| E[HW / SW encoder]
  A[Sound: a mix: the clip track cut like the picture,<br/>an AudioBuffer, or a MixPlan] --> C[AAC / Opus]
  E --> M[FFmpeg mux, audio interleaved]
  C --> M --> Out[mp4 / mov / mkv / webm]
```

The frames are decoded ahead on a thread of their own while the GPU draws the previous one and the encoder takes the one before. The result carries a `report` (`ExportVideoReport`): the GPU, how frames reached it (`decodePath`), the encoder input, the colour description written, the size, the frame count, the picture time and the video decoders open at once (`decoders`).

##### Layers, several videos and still images

A composition can show other files than the exported clip (E24 / E15 / E16):

- **`segments[].source`**: a segment of another video (`{ fromUs, toUs, source: { video } }`, times on that video) or a still image (`{ durationUs, source: { image } }`, timed like a blank, silent). They meet the frame like the clip's segments (`fit`, `crop`; default `fill`) and keep the clip's frame rate.
- **`layers`**: videos or images drawn over the segments for `[fromUs, toUs)` of the output: a `box { cx, cy, w, rotation }` in fractions of the frame (the height follows the cropped picture), `sourceRect { x, y, w, h }`, the part of the picture shown (its corner and size as fractions of the picture; segments zoom with `crop { x, y, zoom }` instead), `shape: 'rect' | 'round' | 'circle'` (anti-aliased; a straight `rect` sits on whole pixels so tiles meet without a seam), `cornerRadius` (of the box's shorter side), `border { width, color }` (width of the frame's shorter side), `opacity`, `z` (an integer), and for videos `sourceInUs` and `volume`.
- **Order:** the segment's picture, then the layers by `z` (equal `z` keeps the list order), then `overlays`, then `texts`: captions are above every layer.
- **Time:** output time t shows the layer frame nearest to `sourceInUs + (t - fromUs)` (the export's frame rule), so a 24 or 60 fps layer on a 30 fps output shows the right frames; past its last frame the last one stays.
- **Sound:** with `audio: { source: 'track' }` the mix has every segment's sound from its own file and every video layer's sound at its `volume` (`0` = silent). Images and `audio: { mix }` / `{ buffer }` exports take no layer sound.
- **Sources:** a `{ video }` is a FileSource (opened natively for the call) or an offline VideoBuffer you opened. Images (JPEG, PNG, HEIC, WebP…) are decoded natively with their EXIF orientation applied (Android `ImageDecoder`, `BitmapFactory` + `ExifInterface` below API 28; iOS ImageIO), straight into a texture, at most the frame's longer side. Layouts (side by side, grids, picture in picture) are boxes the app computes.

```ts
await exportVideo(game, { kind: 'fs', path: '/tmp/facecam.mp4' }, 'mp4', {
  layers: [
    {
      source: { video: { kind: 'fs', path: '/tmp/cam.mp4' } },
      fromUs: 0,
      toUs: 30_000_000,
      box: { cx: 0.82, cy: 0.22, w: 0.26 },
      shape: 'circle',
      border: { width: 0.012, color: '#ffffff' },
      volume: 0.8,
    },
  ],
});
```

```mermaid
flowchart LR
  C[clip segments] --> D0[decoder 1]
  L1[video layer] --> D1[decoder 2]
  L2[video layer] --> D2[decoder 3]
  I[image layer / still] --> T[texture, decoded once]
  B[decoder budget] -. plans .-> D0 & D1 & D2
  D0 & D1 & D2 & T --> S[scene: segment, layers by z, overlays, texts]
  S --> E[encoder]
```

Each video decodes in a session of its own, opened a second before its first frame and closed after its last (before the next one opens; thumbnails and stills close a video right after its last frame), so videos that follow each other share the device's decoders. A hardware decoder that gives up midstream hands over once to the software decoder; the export report names the decoder that finished the job. How many may run at once is the [decoder budget](#decoder-budget-for-compositions); a composition that needs more fails with `VIDEO_DECODER_BUDGET_EXCEEDED` before its first frame. One VideoBuffer cannot be shown twice at the same time (give the second use its own FileSource), and a layer cannot be the exported clip's own buffer.

##### Colour: HDR, Log and LUTs

An export is **SDR by default**: HDR (HLG, PQ, Dolby Vision 8.4 read as its HLG base) and Apple Log clips are tone mapped to 8-bit BT.709 on the compositor, the same picture in the preview, stills and thumbnails. `dynamicRange: 'keepHdr'` writes HDR instead: 10-bit HEVC Main10, BT.2020, HLG or PQ (`hdrFormat`, default the main clip's own).

```ts
const support = await getHdrExportSupport();
await exportVideo(video, { kind: 'fs', path: '/tmp/hdr.mp4' }, 'mp4', {
  codec: 'hevc',
  dynamicRange: support.hlg ? 'keepHdr' : 'sdr',
  // A look for every clip segment; a segment or a layer can carry its own.
  lut: { source: { kind: 'fs', path: '/tmp/look.cube' }, strength: 0.8 },
});
```

```mermaid
flowchart LR
  D[decode the transfer<br/>HLG / PQ / Apple Log / BT.709] --> L[LUT in its input space]
  L --> T[tone map<br/>BT.2390 EETF on the largest channel]
  T --> G[gamut<br/>BT.2020 to BT.709]
  G --> E[encode the output transfer]
  O[colorOverride] -.-> D
```

- **Tone map.** One operator on both platforms: the BT.2390 EETF applied to the largest channel in PQ, from the source's peak (PQ: MaxCLL or the mastering display's maximum, else 1000 cd/m²; HLG: the BT.2100 OOTF at 1000 cd/m²) to 203 cd/m² (BT.2408 reference white) for SDR, or 1000 cd/m² for keep-HDR HLG. Colours inside BT.709 stay as they are on the way from BT.2020; colours outside move towards the grey of their own luminance until they reach the edge.
- **Keep HDR.** HLG and PQ are tagged in the stream and the container (`colr`); PQ also writes the mastering display and the content light level (`mdcv`, `clli`). Android needs a 10-bit HEVC encoder with `FEATURE_HdrEditing` (Main10, or Main10HDR10 for PQ; for HLG `FEATURE_HlgEditing` on Android 15 is enough) and an RGBA1010102 input surface; iOS uses VideoToolbox HEVC Main10. Without one the export fails with `VIDEO_HDR_EXPORT_UNSUPPORTED` instead of writing SDR. `keepHdr` needs `codec: 'hevc'`.
- **Dolby Vision.** A source's Dolby Vision metadata is dropped and its base layer is shown (profile 5, which has no compatible base, is refused). `dolbyVision: 'regenerate'` with keep-HDR HLG (`hdrFormat: 'pq'` with it fails with `VIDEO_INVALID_ARGUMENT`) writes Dolby Vision 8.4 that VideoToolbox derives from the picture (iOS 18 / macOS 15; `getHdrExportSupport().dolbyVision`).
- **Log.** Apple Log (its `logs` sample entry atom; iOS cross-checks AVFoundation's log transfer on 17.2+) is decoded with Apple's published curve and rendered like HLG. Apple Log 2 and Samsung Log are read as `curve: 'log'`: shown as stored, for the maker's LUT with `inputSpace: 'source'` (Samsung's white paper has no licence the SDK can use, so it has no built-in curve). Log footage tagged as Rec.709 takes `colorOverride: { curve: 'log' }`.
- **`colorOverride`** replaces what the file says (`curve`, `primaries`) for wrongly tagged clips.
- **LUTs.** `.cube` files, 1D, 3D or both (3D up to 65³, `DOMAIN_MIN` / `DOMAIN_MAX` and Resolve's input ranges), applied on the GPU with tetrahedral interpolation. `inputSpace` is what the LUT reads: `rec709` (default: the picture rendered to SDR first; with keep-HDR the result is lifted back by the inverse tone map to the source's peak, then tone mapped to the output's peak where that is lower, e.g. Apple Log on HLG), `appleLog`, `linear` (BT.709 linear light, 1.0 = 203 cd/m²) or `source` (the stored signal). `strength` blends it with the picture without it. The SDK bundles no looks. A file that does not parse fails with `VIDEO_INVALID_ARGUMENT` and its line number.
- **Report.** `report.dynamicRange` (`sdr`, `hlg`, `pq`), `bitDepth`, `dolbyVision` (`none` or `8.4`) and the HDR metadata written.

Overlays and texts are SDR graphics; in a keep-HDR export they are placed at 203 cd/m².

#### `getHdrExportSupport()`

```ts
function getHdrExportSupport(): Promise<HdrExportSupport>;
```

```ts
const s = await getHdrExportSupport();
// s ≈ { hlg: true, pq: true, dolbyVision: false, hlgEncoder: 'c2.qti.hevc.encoder', pqEncoder: 'c2.qti.hevc.encoder', reason: '…' }
```

What `dynamicRange: 'keepHdr'` can write on this device: `hlg`, `pq`, `dolbyVision` (regenerated 8.4, Apple only), the HEVC encoder an HLG export (`hlgEncoder`) and a PQ export (`pqEncoder`) would use (the first by rank that writes that format, so they can differ; `''` when the format is not possible), and `reason`. It runs the export's own encoder choice for 10-bit HEVC, so a `false` here is the `VIDEO_HDR_EXPORT_UNSUPPORTED` an export would give. It reads what the encoders declare; an Android encoder that declares Main10 and writes 8 bits is found by the export (it checks the stream's SPS and fails with `VIDEO_HDR_EXPORT_UNSUPPORTED`), and from then on `getHdrExportSupport()` and the export leave that encoder out for the rest of the app's run.

#### `getMaxConcurrentVideoDecoders(stream?)` / `getVideoDecoderBudget(stream?)`

```ts
function getMaxConcurrentVideoDecoders(stream?: { codec?: 'h264' | 'hevc' | 'vp9' | 'av1'; width?: number; height?: number; fps?: number }): Promise<number>;
function getVideoDecoderBudget(stream?: VideoDecodeStream): Promise<VideoDecoderBudget>;
```

How many videos of a stream (default H.264 1280×720 at 30 fps) this device decodes at once: the videos a composition can show together. `getVideoDecoderBudget` gives the parts: `hardware` (the platform's instances, and the frame rate its best hardware decoder sustains at that size over the stream's frame rate), `software` (FFmpeg decoders of that size by CPU cores), `byMemory` (the memory budget over what one decoder of that size holds), `capacity` (what the platform declares: on Android the vendor's measured rates, else the performance points, else the declared block rate; on iOS a table by RAM, also in the simulator, whose VideoToolbox decodes in software).

**`format` / `options`** (`ExportVideoOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `format` | required | `'mp4'` \| `'mov'` \| `'mkv'` \| `'webm'`. Default `codec: 'h264'` still writes H.264/HEVC in a Matroska/WebM shell. Real VP9 WebM is `format: 'webm'` + `codec: 'vp9'`. |
| `codec` | `'h264'` | `'h264'` \| `'hevc'` \| `'vp9'`. `'vp9'` only with `'webm'` or `'mkv'`. |
| `bitrate` | `2_000_000` | Video encoder bitrate (bits/s). |
| `fromUs` / `toUs` | seekable start / end | Half-open range `[fromUs, toUs)` on the video timeline (µs). A source frame is in the range when its midpoint (`ptsUs` + half a frame) is, so the output holds `(toUs - fromUs)` rounded to whole frames, and two ranges that share a boundary hold every frame exactly once. A range shorter than one frame keeps the frame at `fromUs`. The output starts at time 0 with the first kept frame, and the audio is cut at the edges of those frames. `toUs` must be `> fromUs` when both are set. Not together with `segments`. A finished live buffer that dropped its start (ring moved on, capped spool): without `fromUs` the range starts at `seekableStartUs`; a `fromUs` before it, or a `toUs` at or before it, rejects with `VIDEO_FRAME_EVICTED`. |
| `segments` | — | `[{ fromUs, toUs } \| { blankUs }]` placed back to back in this order. `{ fromUs, toUs }`: a range of the clip (µs), with the same rule as `fromUs` / `toUs`; any order, repeats allowed; clamped to the clip, a range outside the clip → `VIDEO_INVALID_ARGUMENT`; a range of the clip that starts before the `seekableStartUs` of a live buffer that dropped its start → `VIDEO_FRAME_EVICTED`. `{ blankUs }`: a gap of `blankUs` µs (≥ 1), see **Blanks** below. Every segment lasts whole frames, see **Segment seams** below. |
| `maxSide` | no cap (`0`) | Longest-edge cap before encode; applies to the canvas when there is one. |
| `canvas` | — | `{ width, height, background? }`: the picture's frame, see **Canvas and framing**. Without it the output has the clip's upright size. |
| `fit` / `crop` | `'fill'` once a canvas or crop is set | How the clip meets the canvas and which part of it shows; the defaults of every clip segment, overridden per segment (`segments[].fit`, `segments[].crop`). |
| `audio` | `{ source: 'track' }` | `'track'`: the clip's sound, cut like the picture (silence where the track has none, e.g. late audio), mono or stereo like the track. `'none'`: video only. `{ source: 'buffer', buffer }`: a **mono or stereo offline** AudioBuffer, frame 0 = output time 0; cut or padded with silence to the output length. A live buffer must be finalized and transferred first. `{ mix }` (or `{ source: 'mix', mix }`): a `MixPlan` or an `AudioMixer` from `react-native-sherpa-onnx/audiomix` ([audiomix.md](./audiomix.md)), time 0 = output time 0, cut or padded like a buffer; a plan gets a mixer for this export only. |
| `overlays` | — | `[{ image, fromUs, toUs, x, y, w, h, opacity? }]`. `image` is a `FileSource` (PNG keeps alpha; JPEG, BMP, TGA). Times are on the **output** timeline, `[fromUs, toUs)`. `x`, `y`, `w`, `h` are fractions (`0..1`) of the output frame; the image is scaled into the rectangle (render it at that pixel size for the sharpest result). Later entries draw on top. |
| `texts` | — | `[VideoText]`: burned-in text and captions drawn natively on the compositor, see **Texts and captions** below. Times are on the **output** timeline. |
| `dynamicRange` | `'sdr'` | `'sdr'`: HDR and Log clips tone mapped to 8-bit BT.709. `'keepHdr'`: 10-bit HEVC HLG / PQ, see **Colour: HDR, Log and LUTs**. |
| `hdrFormat` | the main clip's | `keepHdr`: `'hlg'` or `'pq'` (HLG for Apple Log and Dolby Vision 8.4). |
| `dolbyVision` | `'drop'` | `'regenerate'`: Dolby Vision 8.4 from the picture (keep-HDR HLG, Apple). |
| `colorOverride` / `lut` | — | The colour look of every clip segment (`segments[].colorOverride` / `segments[].lut` override it, `lut: null` removes it; layers carry their own). |
| `textTracks` | — | `[{ cues: [{ fromUs, toUs, text }], language?, title?, default?, codec? }]`: switchable subtitle streams, one per language; cues on the **output** timeline, `\n` = line break. Codec by container: mp4 / mov → `mov_text`, mkv → `subrip` (or `ass` / `webvtt`), webm → `webvtt`. `language` is ISO 639-2 (`deu`, `eng`); mov stores the bibliographic form (`ger`). At most one `default`. Cues past the end are dropped; in mp4 / mov overlapping cues end where the next starts. Needs an FFmpeg build with the subtitle encoders (the SDK prebuilts have them from `9.1-1` on), else `VIDEO_ENCODER_UNAVAILABLE`. |
| `onProgress` | — | `{ percent, encodedUs, phase }`, see below. |
| `background` | — | iOS 26+: `{ identifier, title?, subtitle? }`, run as a `BGContinuedProcessingTask`, see **iOS background**. |
| `signal` | — | Abort → `VIDEO_CANCELLED`. |

Audio follows the container: **mp4/mov → AAC** (at the source rate when AAC supports it, else 48 kHz), **mkv/webm → Opus** (48 kHz), with the sound's channels: mono or stereo (a stereo clip, buffer or mix stays stereo). All three sound sources are mixes inside: the clip's track is one clip per segment, a buffer a one-clip plan, so they share the mixer's frame rule (see [audiomix.md](./audiomix.md)). Audio packets are written alongside the video. Each sound keeps its time against the first kept frame: sound that starts after it (late audio, or a finished live buffer that holds its sound from a little after its oldest frame) follows silence up to its start. No audio track → video-only file. Missing encoder → `VIDEO_ENCODER_UNAVAILABLE` / `VIDEO_CODEC_UNSUPPORTED`. Encode slot full → `VIDEO_ENCODER_BUSY`. CPU decoder busy → `VIDEO_DECODER_BUSY`. Decode cache over budget → `VIDEO_MEMORY_BUDGET_EXCEEDED`. An overlay file that cannot be decoded → `VIDEO_INVALID_ARGUMENT`.

A cancel is seen within milliseconds also while the decoder is slow or stuck (the wait on the decoder checks the flag). A failed or cancelled export (`VIDEO_CANCELLED` included) leaves **no file** at the output path: the trailer is written only for a complete export and the partial output is removed.

**Canvas and framing (E23).** `canvas` sets the size of the file and what fills it where the picture does not; `fit` and `crop` place the clip on it, per segment.

```ts
// A landscape clip as a vertical video: the whole picture over a blurred copy of itself,
// then a zoomed range filling the frame.
const file = await exportVideo(video, { kind: 'fs', path: '/tmp/vertical.mp4' }, 'mp4', {
  canvas: { width: 1080, height: 1920, background: { blur: { radius: 0.04 } } },
  fit: 'fit',
  segments: [
    { fromUs: 0, toUs: 2_000_000 },
    { fromUs: 2_000_000, toUs: 4_000_000, fit: 'fill', crop: { x: 0.3, zoom: 1.6 } },
  ],
});
const { width, height } = await getExportOutputSize(video, { canvas: { width: 1080, height: 1920 } });
```

| Option | Meaning |
| --- | --- |
| `canvas.width` / `height` | The output size in pixels (each 1..16384, made even; `maxSide` then scales both). Presets are plain numbers: 9:16 1080×1920, 1:1 1080×1080, 4:5 1080×1350, 16:9 1920×1080. |
| `canvas.background` | `{ blur: { radius } }`: a blurred copy of the same frame covering the canvas, where the picture does not (`radius` is the Gaussian sigma as a fraction of the canvas's shorter side, 0..0.25, so it looks the same at any `maxSide`). `{ color: '#rrggbb' }` (or `'#rgb'`, sRGB; a solid canvas takes no alpha): a solid colour; the default is black. Blanks are always the colour (black by default). |
| `fit: 'fill'` | The picture covers the canvas and the overflow is cropped (the picture's centre stays). |
| `fit: 'fit'` | The whole picture is drawn inside the canvas, centred, on whole pixels; the background shows around it. A blur background is only drawn where the picture leaves the canvas bare. |
| `crop: { x, y, zoom }` | Zooms into the picture: the visible window is `1 / zoom` (1..32) of the picture (`fill`: of the canvas-aspect window) centred on (`x`, `y`) in `0..1` of the picture (default `0.5`) and never leaves it. With `fit` the zoomed window goes into the same place the whole picture would. |

The rotation and mirror of the clip are applied first, so `fit`, `crop` and the canvas work on the upright picture (a phone video recorded in portrait is a portrait picture). The same scene code draws the export, the preview, `exportVideoFrame` and the thumbnails, so they agree.

```mermaid
flowchart LR
  C[clip frame, coded] --> U[upright picture<br/>rotation and mirror]
  U --> W[window<br/>fill / fit and crop]
  W --> D[drawn into the canvas]
  U -->|cover, downsampled, separable blur| B[blurred background]
  B --> D
  D --> O[encoder]
```

The blur is a Gaussian on a copy of the picture at half the canvas size, halved further until its sigma is at most 4 pixels (so the cost does not grow with the radius), blurred horizontally and vertically, and drawn over the canvas bilinearly.

**Colour description.** The source's description is the container's tags (mp4 / mov `colr`, Matroska `Colour`) with the H.264 / HEVC SPS VUI filling every field the container leaves unspecified, field by field (an mp4 without a `colr` box is opened without a codec probe, so the VUI is its only source; `probeVideo` reads the same). Every export writes its full colour description, in the bitstream (VUI: MediaCodec `color-standard` / `color-transfer` / `color-range`, VideoToolbox colour properties, libvpx colour space and range) and in the container (mp4 / mov `colr`, Matroska / WebM `Colour`). It says what the pixels were converted to:
- the fields the source tags keep their values: its primaries, transfer and matrix;
- a field the source leaves unspecified is the one the compositor read the source with: the matrix inferred from the size (BT.601 below 720 lines, BT.709 from 720), the primaries and transfer that pair with it as MediaCodec's `color-standard` pairs them (BT.601 → SMPTE 170M, BT.709, BT.2020);
- the range is the range of the first decoder that delivers frames (a decoder may rescale: VideoToolbox is asked for video range, an Android decoder reports its own `color-range`); every frame is converted to it, also after a midstream decoder fallback. Blank frames are black in it.

On Android an encoder takes RGB through its input Surface and converts it with a matrix of its own, whatever the colour keys say. The SDK measures that conversion once per encoder (a frame of colour patches, encoded and decoded) and declares what the encoder really does, so the tag stays true (a converter that ignores the keys and uses BT.601 gets a BT.601 tag). So on such a device a BT.709 source can come out tagged SMPTE 170M (BT.601: `smpte170m` primaries, transfer and matrix, `colr` 6/1/6): the pixels were converted with BT.601, and a player that reads the tags shows the colours of the source. An encoder whose conversion cannot be measured is fed NV12 buffers converted by the compositor instead. HDR and Log sources are tone mapped to SDR unless the export keeps HDR (see [Colour: HDR, Log and LUTs](#colour-hdr-log-and-luts)). Limits of the formats: mov's `colr` atom has no range field.

**Blanks.** A `{ blankUs }` segment is a gap in the output: black frames at the output size and frame rate for its length (black level of the clip's colour range). It can sit anywhere: at the start, between ranges, at the end, or alone, which gives a black picture for a sound-only export. The sound in a blank:

| `audio` | In the blank |
| --- | --- |
| `{ source: 'track' }` | Silence (the clip's track has nothing there). |
| `{ source: 'buffer' }` | The buffer plays on: it already covers the whole output timeline. |
| `{ source: 'none' }` | No audio stream. |

Overlays and `textTracks` cues are on the output timeline, so they show on the black as on the clip. A blank needs no decoding; an export of blanks only takes no decoder. Progress counts blank time like clip time. A blank is rounded to whole frames at the output frame rate like a range: black frame k is in the blank when its midpoint is before `blankUs`, and a blank holds at least one frame.

**Segment seams.** Each segment is cut in whole frames, and the next one starts where those frames end:

- A range keeps the frames whose midpoint lies in `[fromUs, toUs)`. On the output timeline it lasts from its first kept frame to the end of its last kept frame, so a boundary inside a frame gives that frame to one range only, and the frame is not shortened.
- Its sound is cut at the same edges, so picture and sound stay aligned at every seam.
- A blank lasts its whole black frames.
- The output length is the sum of these lengths. Overlays, `textTracks` cues and a `buffer` sound are timed on this output timeline.

```mermaid
flowchart LR
  A["range [0, 1.01 s)<br/>frames 0–29 (frame 30's midpoint is past 1.01 s)"] --> B["output 0 – 1.0 s"]
  C["range [3.0 s, 3.51 s)<br/>frames 90–104 (frame 105's midpoint is past 3.51 s)"] --> D["output 1.0 – 1.5 s"]
  E["blank 0.26 s at 30 fps<br/>8 frames (frame 7's midpoint, 0.25 s, is before 0.26 s)"] --> F["output 1.5 – 1.7667 s"]
```

**Where subtitle tracks show.** AVFoundation (AVPlayer on iOS, QuickTime on macOS) lists mp4 and mov tracks as subtitle options with their language, and iOS Photos shows a Captions button for them. In mp4, AVFoundation also offers a "Forced" variant of each track and starts with forced-only subtitles, so the subtitles appear once the viewer picks a language; in mov the `default` track shows right away. AVFoundation cannot open mkv / webm: those need a Matroska-capable player (e.g. VLC, Media3).

**Texts and captions.** `texts` draws text and captions into the picture on the GPU compositor: laid out and rasterised by the platform's text engine (CoreText on iOS, `StaticLayout` on Android), never in JS. The same description goes to `createVideoPreviewPlayer` (`texts`) and `exportVideoFrame`, so the preview shows the picture the export burns in.

```ts
await exportVideo(video, dest, 'mp4', {
  texts: [
    {
      text: 'Every spoken word lights up',
      fromUs: 1_000_000,
      toUs: 4_000_000,
      style: {
        size: 0.06,              // of the frame's short side
        weight: 700,
        color: '#ffffff',
        shadow: { dy: 0.05, blur: 0.05 },
        box: { color: '#0000009e', padding: 0.4, radius: 0.25 },
      },
      position: { x: 0.5, y: 0.85 },   // fractions of the frame; the block's centre
      maxWidth: 0.8,
      words: [ // one entry per whitespace-separated word, on the output timeline
        { fromUs: 1_000_000, toUs: 1_600_000 }, /* … */
      ],
      highlight: { color: '#0a0a0a', box: { color: '#30d158' } },
    },
  ],
});
```

| Field | Meaning |
| --- | --- |
| `text`, `fromUs`, `toUs` | UTF-8 text (`\n` breaks a line; emoji, right-to-left and mixed scripts work), visible for `fromUs <= t < toUs`. |
| `style.fontFamily` / `fontFile` | An installed family (an unknown name falls back to the system font), or a font file (TTF / OTF, any local `FileSource` in an export; `{ kind: 'fs', path }` in a preview). Missing glyphs come from the system's font fallback. |
| `style.weight`, `italic`, `size`, `color`, `align` | CSS weight 100..900; `size` is a fraction of the frame's **short side**; `align` is `left` / `center` / `right` and is absolute, also for right-to-left text. Defaults: 400, upright, 0.05, `#ffffff`, `center`. |
| `style.stroke` | `{ width, color }`: an outline, `width` is the thickness outside the glyph, a fraction of the font size. |
| `style.shadow` | `{ dx, dy, blur, color }` as fractions of the font size; one shadow for the whole text (stroke included). |
| `style.box` | `{ color, padding, radius }`: a box behind the text block, padding and radius as fractions of the font size. |
| `position`, `anchor`, `maxWidth`, `scale`, `opacity` | `position` is where the block's `anchor` (default its centre) sits, fractions of the frame (default `{ x: 0.5, y: 0.85 }`); `maxWidth` is the widest block (box included) as a fraction of the frame width (0.9); `scale` multiplies size, padding and width; `opacity` multiplies the alpha. |
| `words`, `highlight` | `words[i] = { fromUs, toUs }` times the i-th whitespace-separated word (or give `utf16Start` / `utf16End` UTF-16 offsets on every word); `highlight = { color?, box? }` paints the word active at time `t` (`fromUs <= t < toUs`) in `color` and/or on a box. |

Colours are hex strings (`#rgb`, `#rgba`, `#rrggbb`, `#rrggbbaa`) in sRGB, the one colour grammar of the SDK (also for layer borders, the canvas background and peaks images; those last two take no alpha). Every colour crosses to native code as written and is parsed there by one parser: an invalid one fails the call with `VIDEO_INVALID_ARGUMENT` (`VIDEO_PREVIEW_INVALID_ARGUMENT` for a preview, `AUDIO_PEAKS_INVALID_ARGUMENT` for peaks images) naming the field. Layout is done once per text for the output size and the bitmaps are cached per text and style (a caption shown for 100 frames is drawn once; identical captions share their bitmaps; the cache is capped at 64 MB of bitmaps and drops the least recently used ones). The block is placed on whole pixels and drawn 1:1. Text is SDR graphics: on SDR output its colours are literal sRGB, on an HDR output it will sit at graphics white (203 cd/m2, BT.2408) like images. Differences between platforms come from their fonts (SF on iOS, Roboto on Android) and engines, not from the description. Known limits: the shadow of a colour emoji is coloured on Android; a highlight box with a translucent colour doubles its alpha where two neighbouring words' boxes overlap (use an opaque colour or a padding below half the word gap); an invalid description, an unreadable font file → `VIDEO_INVALID_ARGUMENT` before the export starts; a platform without a text engine, or one that fails on a text → `VIDEO_COMPOSE_TEXT_FAILED`. A text is limited to a 4096 px font (`size` x the short side x `scale`) and a bitmap of at most 4096 px per side and 8 Mpx (a long line, a big size or `scale`): above that the call fails at once with `VIDEO_INVALID_ARGUMENT` naming the text (`texts[i]`).

**Overlays.** Every overlay image is decoded and premultiplied once at the start (an image more than twice its box is box-filtered down to it first) and drawn by the GPU with its opacity. The decoded frame cache is not used by the export.

**iOS background.** iOS runs no GPU work in the background. When the app leaves the foreground the export lets the frames in flight finish, reports `paused` and waits; when the app is active again it reports `resumed` and goes on. If the system took the GPU away mid-frame, VideoToolbox invalidated a decoder's session, or it comes back with a new encoder session whose parameter sets differ, the export starts over once from the beginning (`resumed`; the partial file is removed). To keep exporting in the background, pass `background: { identifier, title, subtitle? }`: on iOS 26+ the export runs as a `BGContinuedProcessingTask` that shows its progress, with GPU resources where the device supports them; `identifier` must be listed in the app's Info.plist under `BGTaskSchedulerPermittedIdentifiers` (a wildcard like `com.example.app.export.*` is fine). The system's task is matched to the export by its `identifier`, so two exports at once need two identifiers. When the system takes the task back (its time is up) the task is completed at once and the export pauses until the app is active again. On Android the export goes on in the background.

**Progress** (`ExportVideoProgress`): `percent` runs from 0 to 100 over the whole export and never goes back; 100 comes once, after the file is complete (on Android also after the copy to a `contentUri` destination). Events are sent only when the percent or the phase changes.

| `phase` | What happens |
| --- | --- |
| `audio` | Decoding the clip's sound for the exported ranges (only with `audio: { source: 'track' }`). |
| `video` | Encoding the picture; the sound is encoded alongside. `encodedUs` is the output time written. |
| `finishing` | Writing the end of the file (and copying it to its destination). |
| `paused` | iOS: the app left the foreground; the export waits for the GPU. |
| `resumed` | iOS: the export goes on (or starts over once, see **iOS background**). |

#### `createOfflineAudioBufferFromVideo(video, options?)`

```ts
function createOfflineAudioBufferFromVideo(
  video: OfflineVideoBufferIdSource,
  options?: CreateOfflineAudioBufferFromVideoOptions
): Promise<VideoAudioExtractResult>;
```

```ts
const { audio, mediaStartUs } = await createOfflineAudioBufferFromVideo(video, { targetSampleRateHz: 16000 });
// ≈ {
//   audio: {
//     bufferId: 'off_9ab0…',
//     info: {
//       bufferId: 'off_9ab0…',
//       kind: 'offlinePcmBuffer',
//       state: 'immutable',
//       sampleRate: 16000,
//       channelCount: 1,
//       numSamples: 160000,
//       durationUs: 10000000,
//       storageKind: 'ram',
//     },
//   },
//   mediaStartUs: 0,
//   sourceCodec: 'aac',
//   sourceSampleRate: 48000,
//   sourceChannels: 2,
// }
```

Decodes the container audio track into an [offline AudioBuffer](audiobuffer-offline.md). Needs FFmpeg. Accepts **offline** and **finished live**. Recording live → `VIDEO_BUFFER_INVALID_STATE` (use `createLiveAudioBufferFromLiveVideo`).

No audio track → `VIDEO_NO_AUDIO_TRACK`. `info.audio.decodable === false` → `VIDEO_AUDIO_CODEC_UNSUPPORTED`.

**`options`** (`CreateOfflineAudioBufferFromVideoOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `targetSampleRateHz` omitted | `16000` | Resample to 16 kHz (STT default). |
| `targetSampleRateHz: 0` | — | Keep the source rate. |
| `targetSampleRateHz > 0` | — | Exact output rate. |
| `fromUs` | `0` | Start of the range on the **video** timeline (µs, `>= 0`). |
| `toUs` | end of the track | End of the range (µs, exclusive, `> fromUs`). |
| `onProgress` | — | `{ percent, decodedUs }`. |
| `signal` | — | Abort → `VIDEO_CANCELLED`. |

**Returns** (`VideoAudioExtractResult`)

| Field | Meaning |
| --- | --- |
| `audio` | Offline AudioBuffer ref to pass into STT / enhancement. Release with `releasePipelineAudioBuffer`. |
| `mediaStartUs` | Video-timeline time of PCM sample 0 (µs: edit list, late audio, or `fromUs`). The encoder priming the container declares is not sound and is dropped: an MP4 edit list (1024 samples for AAC from FFmpeg, 2112 from Apple's encoder, the MP3 encoder delay), else an iTunSMPB tag, and the Opus pre-skip / Matroska codec delay. A range that starts before the first real sample starts at that sample: for such a clip `mediaStartUs` is the time of the first sound (0), not 21 ms before it. `audio.startUs` of the track info is that time too. A clip that declares no priming (a typical phone recording) starts at its first packet; nothing is guessed from the codec. A whole-track extract ends where the container declares the track ends. A finished live buffer that dropped its first audio (a ring-only or `maxDuration` buffer) holds its audio from its oldest packet on: the extract starts there (decoded without the packet before it), `mediaStartUs` is that packet's time, and a range that ends before it rejects with `VIDEO_FRAME_EVICTED`. |
| `sourceCodec` / `sourceSampleRate` / `sourceChannels` | Container track before resample. |

Preview playback of the same track is a separate API (`react-native-sherpa-onnx/videopreview`); it does not play through this AudioBuffer.

---

## Formats

FFmpeg demuxes the container. Pixels use the shared codec layer ([codecs.md](./codecs.md)): platform HW, then platform SW, then opt-in bundled FFmpeg (`ffmpeg-vsw`). Default policy `preferHardware`. Strict `hardware` fails when no HW session is usable. No FFmpeg → `VIDEO_FFMPEG_DISABLED` on open. Sniff is by container, not extension (`probeVideoFileContainer`).

| | Import | Export (`exportVideo`) |
| --- | --- | --- |
| **Containers** | MP4 / MOV / M4V / 3GP (`mov`); MKV / WebM (`matroska`) | `'mp4'` \| `'mov'` \| `'mkv'` \| `'webm'` |
| **Video codecs** | **H.264**, **HEVC**, **VP9** | `'h264'` (default) \| `'hevc'` \| `'vp9'` (MediaCodec if present, else bundled `libvpx-vp9`) |
| **Audio** | AAC, MP3, Opus, Vorbis, FLAC, pcm_s16le, pcm_f32le (`decodable: true`) | mp4/mov → AAC; mkv/webm → Opus. No track → video-only |
| **Else** | Other video codecs (VP8, AV1, …) → `VIDEO_CODEC_UNSUPPORTED`. No video stream → `VIDEO_NO_VIDEO_TRACK`; other containers → `VIDEO_CONTAINER_UNSUPPORTED` | `codec: 'vp9'` requires `webm`/`mkv`. Default `webm`+`h264` stays an H.264 Matroska/WebM shell. `'mov'` needs the `mov` muxer in the FFmpeg prebuilt (pin ≥ 8.1.3-1); missing muxer → `VIDEO_ENCODE_FAILED`. |

| Audio in container | |
| --- | --- |
| AAC, MP3, Opus, Vorbis, FLAC, pcm_s16le, pcm_f32le | `decodable: true` — extract / preview |
| AC-3 and anything else | extract → `VIDEO_AUDIO_CODEC_UNSUPPORTED`; preview continues muted (`unsupportedCodec`) |

Extract → `OfflineAudioBuffer` float32. Image bridge / `exportVideoFrame`: RGB stills `jpeg` \| `png` \| `webp` \| `heic` (encode policy in [imagebuffer-offline.md](imagebuffer-offline.md)). Clip export: `exportVideo` (HW encode + FFmpeg mux). Internal decode planes: NV12 / Gray8 / RGB24.

**RGB conversion.** Frames are decoded to NV12 and converted to RGB with the stream's matrix (container tag, else the SPS VUI, else BT.709 from 720 lines up and BT.601 below) and the range of the buffer the decoder hands out. FFmpeg passes the stream's range through, so a full-range source (`yuvj420p`) keeps its black and white. VideoToolbox (iOS) is asked for video-range NV12 and rescales a full-range stream to it, so the buffer is limited whatever the source said. MediaCodec reports the range of its output (`color-range`); a stream that does not say is read with its own range. Decoded frames are cached with the matrix and range of the decoder that produced them, so after a midstream decoder fallback each frame is still read with its own, whichever decoder delivers it.

Out of scope: AVI, MPEG-TS, FLV, AV1 / VP8 decode or encode, bundled SW H.264/HEVC **encoders**, packet-copy remux. Bundled SW H.264/HEVC **decode** is the opt-in `ffmpeg-vsw` variant. VP9 SW decode (`ffmpeg.vp9`) is in **default** FFmpeg; VP9 SW encode (`libvpx-vp9`) is registered when that encoder is present.

## JS Events

Offline video buffers have **no subscribe API**. Opening a file (`createOfflineVideoBufferFromFile`), sampling frames (`createOfflineImageBufferFromVideo` / `exportVideoFrame`), and clip export (`exportVideo`) are one-shot native calls.

Create-time callbacks exist on **image sampling**, **audio extract**, and **clip export**:

| Callback / control | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `{ percent, completed, total, ptsUs }` | during `createOfflineImageBufferFromVideo` | Native channel `decodeProgress`, filtered by `operationId`. `completed`/`total` are selected presentation frames copied; `ptsUs` is the last copied frame. Empty window emits `{ percent: 100, completed: 0, total: 0, ptsUs: 0 }` once. |
| `onProgress` | `{ percent, decodedUs }` | during `createOfflineAudioBufferFromVideo` | Native channel `decodeProgress`, filtered by `operationId`. `decodedUs` is the audio time decoded from the start of the track (µs), not video PTS. |
| `onProgress` | `{ percent, encodedUs, phase }` | during `exportVideo` | Same native channel `decodeProgress`. `encodedUs` is the output time written; `phase` is `audio` / `video` / `finishing`. |
| `signal` | `AbortSignal` | caller aborts | rejects with `VIDEO_CANCELLED` |

```ts
const controller = new AbortController();
const images = await createOfflineImageBufferFromVideo(video, {
  sampling: 'fps',
  fps: 2,
  onProgress: (e) => console.log(e.percent, e.completed, e.total, e.ptsUs),
  signal: controller.signal,
});
const { audio } = await createOfflineAudioBufferFromVideo(video, {
  targetSampleRateHz: 16000,
  onProgress: (e) => console.log(e.percent, e.decodedUs),
  signal: controller.signal,
});
// controller.abort();
```

Live ingest / ring updates: [videobuffer-streaming.md — JS Events](videobuffer-streaming.md#js-events). Preview playback events: [videopreview.md](videopreview.md) (`player.addListener`).

---

## Types and constants

Canonical TypeScript types: [`src/videobuffer/types.ts`](../src/videobuffer/types.ts).

| Name | Role |
| --- | --- |
| `OfflineVideoBufferHandle` | Branded string id (`vid_off_…`). |
| `OfflineVideoBufferRef` | `{ bufferId, info }` from create. |
| `OfflineVideoBufferIdSource` | Ref, handle, raw id, **or** finished live ref/handle. |
| `PipelineVideoBufferIdSource` | Offline **or** live (recording / finished). |
| `OfflineVideoBufferInfo` | Metadata (`kind: 'offlineVideoBuffer'`, `state: 'immutable'`). |
| `VideoAudioTrackInfo` | `codec`, `decodable`, `sampleRate`, `channels`, `startUs`, `durationUs`. |
| `CreateOfflineImageBufferFromVideoOptions` | `sampling`, `fps`, `uniformCount`, `timesUs`, `maxSide`, `onProgress`, `signal`. |
| `ExportVideoFrameOptions` | `format`, `maxSide`, `quality`, `encodePolicy`. |
| `ExportVideoOptions` | `codec`, `bitrate`, `fromUs`, `toUs`, `segments`, `maxSide`, `audio`, `overlays`, `texts`, `dynamicRange`, `hdrFormat`, `dolbyVision`, `colorOverride`, `lut`, `onProgress`, `signal`. |
| `ExportVideoSegment` | `ExportVideoClipSegment` \| `ExportVideoBlankSegment`. |
| `ExportVideoClipSegment` | `{ fromUs, toUs }` range of the clip. |
| `ExportVideoBlankSegment` | `{ blankUs }`: black picture (silent clip sound) for `blankUs` µs. |
| `ExportVideoAudio` | `{ source: 'track' }` \| `{ source: 'none' }` \| `{ source: 'buffer', buffer }`. |
| `ExportVideoOverlay` | `{ image, fromUs, toUs, x, y, w, h, opacity? }`. |
| `VideoText` / `VideoTextStyle` / `VideoTextWord` / `VideoTextHighlight` | E26 text: `{ text, fromUs, toUs, style?, position?, anchor?, maxWidth?, scale?, opacity?, words?, highlight? }`; `style` = `{ fontFamily?, fontFile?, weight?, italic?, size?, color?, stroke?, shadow?, box?, align? }`; `{ fromUs, toUs, utf16Start?, utf16End? }`; `{ color?, box? }`. |
| `ExportVideoTextTrack` / `ExportVideoTextCue` / `ExportVideoTextCodec` | `{ cues, language?, title?, default?, codec? }` / `{ fromUs, toUs, text }` / `'mov_text'` \| `'subrip'` \| `'ass'` \| `'webvtt'`. |
| `ExportVideoProgress` / `ExportVideoPhase` | `{ percent, encodedUs, phase }`; `'audio'` \| `'video'` \| `'finishing'`. |
| `CreateOfflineAudioBufferFromVideoOptions` | `targetSampleRateHz`, `fromUs`, `toUs`, `onProgress`, `signal`. |
| `VideoAudioExtractResult` | `{ audio, mediaStartUs, sourceCodec, sourceSampleRate, sourceChannels }`. |
| `VideoFileDurationProbe` | `{ durationUs, isExact }` from `probeVideoFileDuration`. |
| `VideoFileContainerProbe` | `{ inputFormatName, codecName, codedWidth, codedHeight, audioCodecName? }`. |
| `VideoProbe` / `VideoProbeColor` / `VideoColorCurve` | `probeVideo`'s result; `color` = `{ primaries, transfer, matrix, range, curve, bitDepth, dolbyVision?, masteringDisplay?, contentLight? }`; `'sdr'` \| `'hlg'` \| `'pq'` \| `'appleLog'` \| `'log'` \| `'unknown'`. |
| `VideoDynamicRange` / `HdrExportSupport` | `'sdr'` \| `'keepHdr'`; `{ hlg, pq, dolbyVision, encoder, reason }` from `getHdrExportSupport`. |
| `VideoColorOverride` / `VideoLut` / `VideoColorLook` | `{ curve?, primaries? }`; `{ source, strength?, inputSpace? }`; `{ colorOverride?, lut? }` (E25 looks of an export, segment or layer). |

---

## Budgets

The SDK caps **decoded pixels** and **concurrent codec sessions** so a clip job fails with a `VIDEO_…` code instead of taking the process down. Both depend on the device **RAM class**. `getCodecInfo()` reports `ramClass` and slot `max` / `inUse`.

| Cap | What it limits | How it is set | Exhausted code |
| --- | --- | --- | --- |
| **Decoded-frame memory** | Cached NV12 / Gray8 / RGB frames across **all** open video buffers | Auto from device RAM class. Not configurable from JS. | `VIDEO_MEMORY_BUDGET_EXCEEDED` |
| **Codec slots** | Concurrent HW/SW decode, display, and encode sessions | Auto from the same RAM class (and OEM instance hints), overridable with [`configureCodecs({ budgets })`](codecs.md) **1–4** | `VIDEO_DECODER_BUSY` / `VIDEO_ENCODER_BUSY` / `VIDEO_PREVIEW_DECODER_BUSY` |

These codes appear on pixel work: `createOfflineImageBufferFromVideo`, `exportVideoFrame`, `exportVideo`, preview. `createOfflineVideoBufferFromFile` only opens the file. Audio extract does not use either cap.

How much you can do at once depends on **device RAM**, **how many video / image buffers you still hold**, **how large you decode** (`maxSide`, `'all'` vs `'fps'` / `'keyframes'`), and **how many jobs run in parallel**.

### Decoded-frame memory

Shared across every open video buffer. Classified from total device RAM:

| RAM class | Device RAM | Decoded-frame cap |
| --- | --- | --- |
| `low` | ≤ 3 GiB | 24 MiB |
| `mid` | ≤ 6 GiB | 48 MiB |
| `high` | ≤ 12 GiB | 96 MiB |
| `veryHigh` | > 12 GiB | 160 MiB |

Over the cap → `VIDEO_MEMORY_BUDGET_EXCEEDED`. Typical triggers: several clips left open, full-resolution copies, or parallel image-from-video / `exportVideo`. `maxSide` and a sparser `sampling` keep a job smaller. An [ImageBuffer](imagebuffer-offline.md) from a clip is extra memory until `releasePipelineImageBuffer`; the video side stays until `releasePipelineVideoBuffer`.

Live recording uses a separate per-buffer ring (`ringMs`) — see [videobuffer-streaming.md](videobuffer-streaming.md).

When the OS signals memory pressure, the SDK drops the decoded frames no lease holds (on a critical signal also the decode sessions and idle decoders) and reports it with `onMemoryPressure` from `react-native-sherpa-onnx/memory` — see [memory-pressure.md](memory-pressure.md).

### Codec slots

How many decode / preview / encode sessions may run at once. Defaults follow the same RAM class:

| RAM class | `hwVideoDecode` | `hwVideoDisplay` | `hwVideoEncode` | `swVideoDecode` |
| --- | --- | --- | --- | --- |
| `low` / `mid` | 1 | 1 | 1 | 1 |
| `high` | 2 | 1 | 1 | 2 |
| `veryHigh` | 2 | 1 | 2 | 2 |

`configureCodecs({ budgets: { hwVideoDecode: 2 } })` changes a slot in **1–4**. That does not raise the decoded-frame MiB cap. Preview uses `hwVideoDisplay`; OCR, image-from-video, and export decode use `hwVideoDecode`. A full slot → `VIDEO_DECODER_BUSY` / `VIDEO_ENCODER_BUSY` / `VIDEO_PREVIEW_DECODER_BUSY`: wait or run one job at a time. No decoder for the policy → `VIDEO_DECODER_UNAVAILABLE` / `VIDEO_ENCODER_UNAVAILABLE` — change policy, do not retry the same call.

### Decoder budget for compositions

A composition with layers or segments of other videos decodes every video in a session of its own, under one budget for all of them (export, stills, thumbnails, the preview):

1. **Hardware** while the summed load (each stream's frame rate over the rate the hardware sustains at its size) stays at most 1 and the platform's instances last.
2. **Software** (FFmpeg) after that, up to a count by CPU cores (a quarter of the cores at 720p, one at 1080p, none at 4K).
3. **Memory:** everything within a budget by RAM (192 MB up to 3 GB, 384 MB up to 6 GB, 768 MB up to 12 GB, else 1.5 GB), one decoder of w × h counted as 21 × w × h bytes.

Previews and exports that run at the same time share it. The composition's sources keep one codec slot of their class (they share the call's owner), so the slots above do not limit them. Planning and reserving happen under one lock, so compositions planned at the same time cannot both take the last decoders. A clip alone (a plain preview, an export, a still, thumbnails) is one decoder that never fails the plan, but it is counted while it runs, so a composition planned meanwhile sees it. A preview keeps its decoder slot for as long as it plays: a batch of thumbnails of a clip the preview decodes in software fails at once with `VIDEO_DECODER_BUSY` (the codec slot, not this budget). Over the budget → `VIDEO_DECODER_BUDGET_EXCEEDED`, with what it needs and what the device runs:

```
VIDEO_DECODER_BUDGET_EXCEEDED: the composition decodes 9 videos at once (output frame 0, source 8 h264 1280x720@30); this device runs 8 such decoders at once (getMaxConcurrentVideoDecoders: 6 hardware, 2 software, 9 by memory)
```

The preview keeps each video of its composition open for the whole composition (the export opens them in turn), so a preview holds at most `getMaxConcurrentVideoDecoders` videos in all; `setComposition` refuses a composition over that with the same error.

The reported count is what a device sustains: as many 720p layers as it leaves room for preview at full frame rate without dropped frames, and one more is refused. An export with three 720p layers takes about twice as long as the clip alone. On Android the count comes from the vendor's measured decoding rates when the platform has them; the declared block rate alone would allow far fewer.

### If a budget code is thrown

JS throws `Error` with message `VIDEO_…: …`. Read the prefix. `codecReason` (`not-present`, `configure-failed`, …) is extra detail on unavailable — see [codecs.md](codecs.md).

| Code | Means | What to do |
| --- | --- | --- |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | A new decoded/RGB frame does not fit after evicting this buffer’s unpinned cache. Usually too many open clips, full-res copies, or parallel exports. | `releasePipelineVideoBuffer` / `releasePipelineImageBuffer` on work you are done with. Lower `maxSide`. Sample `'fps'` / `'keyframes'` instead of `'all'`. Run **one** image-from-video or `exportVideo` at a time. Retry **once** after release — not in a tight loop. |
| `VIDEO_DECODER_BUSY` | Decoder exists; SDK slot cap is full (`inUse === max`). | Serialize decode / export. Wait for `subscribeCodecEvents` `slotFreed`. Optionally raise `budgets` (still 1–4). |
| `VIDEO_DECODER_UNAVAILABLE` | No usable decoder for the resolved policy (`not-present`, `configure-failed`, `os-too-old`). | Do not retry the same policy. Default `preferHardware` already falls back to platform SW. Strict `hardware` on a SW-only device will keep failing. Bundled FFmpeg SW needs the `ffmpeg-vsw` variant. |
| `VIDEO_ENCODER_BUSY` | Encoder exists; encode slot is full. | Serialize `exportVideo`. Wait for `slotFreed` on `hwVideoEncode`. |
| `VIDEO_ENCODER_UNAVAILABLE` | No usable encoder for `codec` / policy. | Check `codec` (`h264` / `hevc`) and `encodePolicy`. Do not retry the same call. |
| `VIDEO_PREVIEW_DECODER_BUSY` | Every display decoder slot a preview's view may use is taken. | Destroy the other preview, or raise `hwVideoDisplay` (1–4). The view attaches by itself when a slot frees; `play()` rejects until then. A preview without a view plays its sound. |
| `VIDEO_DECODE_FAILED` / `VIDEO_ENCODE_FAILED` | Session died mid-stream (bad frame, encoder `NO_MEMORY`, mux). On iOS, VideoToolbox invalidates a decoder session in the background: frame access, iteration and export open the decoder again once and go on; only a session that is lost again right after being opened reports `VIDEO_DECODE_FAILED`. The software-tier preview does the same and re-seeks, and reports `VIDEO_DECODE_FAILED` in the error event if it keeps failing. | Not a budget miss. Releasing other work can help a one-shot retry; looping the same call will not. |

```ts
import { subscribeCodecEvents } from 'react-native-sherpa-onnx/codec';

function videoCode(e: unknown): string {
  const m = e instanceof Error ? e.message : String(e);
  return m.split(':')[0] ?? '';
}

const video = await createOfflineVideoBufferFromFile(source);
try {
  const images = await createOfflineImageBufferFromVideo(video, {
    sampling: 'fps',
    fps: 2,
    maxSide: 1280,
  });
  await releasePipelineImageBuffer(images);
} catch (e) {
  const code = videoCode(e);
  if (code === 'VIDEO_MEMORY_BUDGET_EXCEEDED') {
    // release other clips, lower maxSide, retry once
  }
  if (code === 'VIDEO_DECODER_BUSY') {
    // slot full — wait for slotFreed, or run this job later
  }
  if (code === 'VIDEO_DECODER_UNAVAILABLE') {
    // no usable decoder for this policy — do not retry the same call
  }
} finally {
  await releasePipelineVideoBuffer(video);
}

subscribeCodecEvents((e) => {
  if (e.type === 'slotFreed') {
    // retry a queued decode / export
  }
});
```

---

## Error codes

Thrown / rejected as `VIDEO_…`: an `Error` whose `code` is the code, from JS checks and native rejections alike (JS messages start with `VIDEO_…: `). Budget codes: [Budgets](#budgets).

| Code | Typical cause |
| --- | --- |
| `VIDEO_INVALID_ARGUMENT` | Malformed id, `fromUs` / `toUs`, sampling fields. |
| `VIDEO_BUFFER_NOT_FOUND` | Released or unknown id. |
| `VIDEO_BUFFER_KIND_MISMATCH` | Live recording passed where an offline/finished clip is required. |
| `VIDEO_BUFFER_INVALID_STATE` | Offline extract / export / still / thumbnails on a **recording** live buffer, or a composition source that is still recording: finish the live buffer first. |
| `VIDEO_FFMPEG_DISABLED` | File open, probe, audio extract, or `exportVideo` mux with FFmpeg compiled out. |
| `VIDEO_DURATION_UNKNOWN` | Probe could not read or estimate duration. JS wrappers return `null`. |
| `VIDEO_CONTAINER_UNSUPPORTED` | Container not in the v1 set. |
| `VIDEO_NO_VIDEO_TRACK` | Audio-only file. |
| `VIDEO_NO_AUDIO_TRACK` | Extract audio but the clip has no audio. |
| `VIDEO_CODEC_UNSUPPORTED` | Video codec not H.264/HEVC/VP9, or no usable decoder/encoder for the resolved policy. |
| `VIDEO_ENCODER_BUSY` | Encode slot full. See [Budgets](#budgets). |
| `VIDEO_ENCODER_UNAVAILABLE` | No usable encoder for the requested `codec` / policy. See [Budgets](#budgets). |
| `VIDEO_ENCODE_FAILED` | Encode or mux error during `exportVideo`. |
| `VIDEO_AUDIO_CODEC_UNSUPPORTED` | Audio codec not in the SDK FFmpeg build. |
| `VIDEO_DECODER_BUSY` | Decode slot full. See [Budgets](#budgets). |
| `VIDEO_DECODER_UNAVAILABLE` | No usable decoder for the resolved policy. See [Budgets](#budgets). |
| `VIDEO_DECODER_BUDGET_EXCEEDED` | A composition shows more videos at once than the device decodes. See [Decoder budget for compositions](#decoder-budget-for-compositions). |
| `VIDEO_GPU_UNAVAILABLE` | No GPU compositor here (no OpenGL ES 3.0 / Metal device), or the GPU refused the work (iOS in the background: a still or thumbnails). Exports, stills, thumbnails and composition previews need it. |
| `VIDEO_SW_DECODER_DISABLED` | Bundled SW decode requested but `ffmpeg-vsw` is not present / `avcodec_find_decoder` failed. |
| `VIDEO_DECODE_FAILED` | Decode error on a frame. |
| `VIDEO_AUDIO_DECODE_FAILED` | Audio extract produced no PCM in range / decode error. |
| `VIDEO_FRAME_OUT_OF_RANGE` | `ptsUs` / `timesUs` outside the clip. |
| `VIDEO_FILE_CORRUPT` | Demux/index failed. |
| `VIDEO_CANCELLED` | `signal` aborted image-from-video, audio extract, or `exportVideo`. |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | Decode/RGB copy exceeded the process decoded-frame cap. See [Budgets](#budgets). |
| `VIDEO_HDR_EXPORT_UNSUPPORTED` | `dynamicRange: 'keepHdr'` (or `dolbyVision: 'regenerate'`) without an encoder that writes it. See `getHdrExportSupport()`. |
| `VIDEO_COMPOSE_TEXT_FAILED` | The platform text engine is missing or failed on one of the `texts` (a bitmap too large for it, a broken font): change or drop the texts. |
| `VIDEO_COMPOSE_INTERNAL_ERROR` | A compositor or encoder pipeline invariant failed. An SDK bug: report it with the message; running the export again may work. |

Preview-only codes (`VIDEO_PREVIEW_…`) are documented in [videopreview.md](videopreview.md).

---

## See also

- [Pipeline video buffers — live / streaming](videobuffer-streaming.md)
- [Video preview](videopreview.md)
- [Audio mixer](audiomix.md) (`exportVideo` `audio: { mix }`)
- [Audio peaks](audiopeaks.md) (waveforms for a timeline; `renderVideoThumbnails` gives its thumbnails)
- [Pipeline image buffers — offline](imagebuffer-offline.md) (`source.ptsUs` on sampled frames)
- [Pipeline audio buffers — offline](audiobuffer-offline.md)
- [OCR — offline](ocr-offline.md)
- [fileio.md](fileio.md) (`FileSource` / `FileDestination` / `ResolvedFileRef`)
- [Codec policies](codecs.md) (slot budgets, `codecReason`, `slotFreed`)
- [Disabling FFmpeg](disable-ffmpeg.md)

---

<details>
<summary>Use case examples</summary>

**OCR a clip at 2 fps, keep timestamps**

```ts
const video = await createOfflineVideoBufferFromFile({
  kind: 'fs',
  path: '/tmp/clip.mp4',
});
const images = await createOfflineImageBufferFromVideo(video, {
  sampling: 'fps',
  fps: 2,
  maxSide: 1280,
});
const page = await ocr.recognize(images, textOut, { granularity: 'line' });
// spans on `textOut` include ptsUs from each frame’s source PTS
```

**STT a time range**

```ts
const { audio, mediaStartUs } = await createOfflineAudioBufferFromVideo(video, {
  targetSampleRateHz: 16000,
  fromUs: 5_000_000,
  toUs: 25_000_000,
});
const text = await recognizer.recognize(audio);
```

**Still at a keyframe for sharing**

```ts
const keys = await getVideoKeyframeTimes(video, { fromUs, toUs }, 64);
const file = await exportVideoFrame(video, keys[3] ?? fromUs, {
  kind: 'fs',
  path: '/tmp/poster.jpg',
});
```

</details>

---

## Native crash diagnostics

If the process dies in native code (TOCTOU, use-after-release), capture a tombstone / logcat crash dump and include it with the buffer ids and the API sequence (create → OCR/export/extract → release).
