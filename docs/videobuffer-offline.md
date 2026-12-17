# Pipeline video buffers — offline (`videobuffer`)

## Introduction

**Immutable offline clips:** one file-backed video, indexed on open and decoded on demand. Used as input for **batch** OCR (via ImageBuffer), STT (via AudioBuffer), stills, thumbnails, clip export and [Video preview](videopreview.md).

**Import path:** `react-native-sherpa-onnx/videobuffer`

For rolling ingest (`recording` → `finished`), see [Pipeline video buffers — live / streaming](videobuffer-streaming.md). A **finished** live buffer is accepted by every offline API on this page.

| Constraint | Effect on API use |
| --- | --- |
| **Decode / encode tiers** | Pixels use the shared codec layer ([codecs.md](codecs.md)). Default policy `preferHardware` (platform HW, then platform SW, then opt-in bundled FFmpeg). Strict `hardware` fails when no HW session is usable. Opening a file still succeeds without a decoder. |
| **FFmpeg required to open a file** | `probeVideoFileDuration`, `probeVideoFileContainer`, `createOfflineVideoBufferFromFile` and `exportVideo` (mux) reject with `VIDEO_FFMPEG_DISABLED` when FFmpeg is compiled out; the two probe wrappers return `null`. See [disable-ffmpeg.md](disable-ffmpeg.md). |
| **GPU required to render** | `exportVideo`, `exportVideoFrame`, `renderVideoThumbnails` and composition previews draw on the GPU compositor (OpenGL ES 3.0 on Android, Metal on iOS). Without one they reject with `VIDEO_GPU_UNAVAILABLE`; there is no CPU fallback. |
| **Time axis** | Video times are **microseconds** (`ptsUs`, `fromUs` / `toUs`, `timesUs`, `seekableStartUs`), audio extract and OCR spans included (`TextSpatialSpan.ptsUs` is the frame's `source.ptsUs`). |
| **Resource budgets** | Two caps: **decoded-frame RAM** (from device RAM) and **codec slots** (`configureCodecs`, 1–4). See [Budgets](#budgets). |

---

## Concepts

| Kind | Id prefix | State | Typical use |
| --- | --- | --- | --- |
| **[Offline buffer](videobuffer-offline.md)** | `vid_off_<uuid>` | `immutable` | Batch OCR / STT, stills, thumbnails, export, preview of a completed take. |
| **[Live buffer](videobuffer-streaming.md)** | `vid_live_<uuid>` | `recording` → `finished` | Camera / file ingest, live preview, then **finalize** and reuse as offline. |

**Offline and live work together:** both use **stable buffer ids**. Pass a **finished** live ref (`LiveVideoBufferFinishedRef`) into `createOfflineImageBufferFromVideo`, `createOfflineAudioBufferFromVideo`, `exportVideoFrame`, `renderVideoThumbnails`, `exportVideo` or a preview. While `recording`, use the [live](videobuffer-streaming.md) APIs.

**Why this is fast:** apps pass **ids**; frames and PCM stay native. Decode happens on demand, not as a full RGB dump through the JS bridge.

**Compositions:** `exportVideo`, `exportVideoFrame`, `renderVideoThumbnails` and the preview take the same description of an output: [segments and blanks](#segments-blanks-and-seams), a [canvas](#canvas-and-framing), [layers](#layers-several-videos-and-still-images), [overlays](#overlays), [texts](#texts-and-captions) and [colour looks](#colour-hdr-log-and-luts). The same description gives the same picture in all four.

---

## Main API (summary)

### General

- `getPipelineVideoBufferInfo`, `getVideoKeyframeTimes`, `releasePipelineVideoBuffer`

### Probe (no buffer)

- `probeVideoFileDuration`, `probeVideoFileContainer`, `probeVideo`
- `getExportOutputSize`, `getHdrExportSupport`, `getMaxConcurrentVideoDecoders`, `getVideoDecoderBudget`

### Offline buffer

- `createOfflineVideoBufferFromFile`

### Conversion: Video buffer --> Image / Audio buffer

- `createOfflineImageBufferFromVideo` (sampled frames for OCR / ML)
- `createOfflineAudioBufferFromVideo` (the audio track for STT / enhancement)

### Render

- `exportVideoFrame` (one still), `renderVideoThumbnails` (a thumbnail strip), `exportVideo` (a video file)

Codec policies and slot budgets are set with `configureCodecs` from `react-native-sherpa-onnx/codec` ([codecs.md](codecs.md)).

Types: see [`src/videobuffer/types.ts`](../src/videobuffer/types.ts). Creating a buffer returns an **`OfflineVideoBufferRef`** (`info` + `OfflineVideoBufferHandle`). Buffer parameters take an **`OfflineVideoBufferIdSource`** or **`PipelineVideoBufferIdSource`**: the ref, a finished live ref, a branded handle, or a raw string id.

---

## Quick start

Typical batch job: open a clip, sample frames for OCR, export one still, extract the audio for STT, export a cut, then release.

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

const source = { kind: 'fs' as const, path: '/tmp/clip.mp4' };

// 1) Cheap sniff from the file bytes: no buffer, no pixel decode.
const duration = await probeVideoFileDuration(source);
const container = await probeVideoFileContainer(source);
console.log(duration?.durationUs, container?.inputFormatName, container?.codecName);

// 2) Open once. Pixels are not decoded yet.
const video = await createOfflineVideoBufferFromFile(source);
const info = await getPipelineVideoBufferInfo(video);
const fromUs = info.seekableStartUs ?? 0;
const toUs = info.seekableEndUs ?? fromUs;
const keys = await getVideoKeyframeTimes(video, { fromUs, toUs }, 256);

// 3) About 2 frames per second into an ImageBuffer for OCR (longest side capped).
const images = await createOfflineImageBufferFromVideo(video, { sampling: 'fps', fps: 2, maxSide: 1280 });
const frame0 = await getOfflineImageBufferFrameInfo(images, 0);
console.log(frame0.source?.ptsUs); // OCR spans carry this ptsUs

// 4) One JPEG at the first keyframe.
await exportVideoFrame(video, keys[0] ?? fromUs, { kind: 'fs', path: '/tmp/frame.jpg' }, { format: 'jpeg', maxSide: 1280 });

// 5) The audio track as a 16 kHz AudioBuffer for STT / enhancement.
const extract = await createOfflineAudioBufferFromVideo(video, { targetSampleRateHz: 16000 });
console.log(extract.mediaStartUs, extract.audio.info.sampleRate);

// 6) The first 10 s as an H.264 MP4.
const clip = await exportVideo(video, { kind: 'fs', path: '/tmp/clip-10s.mp4' }, 'mp4', {
  toUs: fromUs + 10_000_000,
  maxSide: 1280,
});
console.log(clip.path, clip.report?.frames);

await releasePipelineVideoBuffer(video);
await releasePipelineImageBuffer(images);
await releasePipelineAudioBuffer(extract.audio);
```

The common pattern is: open once, pass the ref into OCR / STT / render / preview, then release every buffer explicitly.

---

## API reference

All signatures below are exported from `react-native-sherpa-onnx/videobuffer`. Buffer arguments accept `OfflineVideoBufferIdSource` (ref, handle, finished live ref / handle, or string) unless noted.

Ref-first usage is recommended. Malformed ids reject early with `VIDEO_INVALID_ARGUMENT`.

### General

#### `getPipelineVideoBufferInfo(source)`

```ts
function getPipelineVideoBufferInfo(
  source: PipelineVideoBufferIdSource
): Promise<PipelineVideoBufferInfo>;
```

```ts
const info = await getPipelineVideoBufferInfo(video);
console.log(info.frameCount, info.seekableEndUs, info.audio?.decodable);
```

Fresh metadata of a buffer: frame count, seek window, audio track. Offline clips are immutable, so `video.info` from create holds the same; the call matters for **live** buffers (`kind: 'liveVideoBuffer'`), whose `ref.info` is only a creation snapshot — see [info lifecycle](videobuffer-streaming.md#info-lifecycle-live-buffers).

**Returns** (`OfflineVideoBufferInfo`)

| Field | Meaning |
| --- | --- |
| `kind` / `state` | `'offlineVideoBuffer'` / `'immutable'`. |
| `frameCount` | Indexed presentation frames. |
| `seekableStartUs` / `seekableEndUs` | Inclusive seek window (µs). Use these for `getVideoKeyframeTimes` and `timesUs`. |
| `audio` | `VideoAudioTrackInfo`, or `null` without an audio track (not an error). |
| `decoder` | The codec decision of the open (`CodecDecision`, see [codecs.md](codecs.md)), when one was made. |

**Returns** `audio` (`VideoAudioTrackInfo | null`)

| Field | Meaning |
| --- | --- |
| `codec` | Container codec name (`aac`, `opus`, `ac3`, …). |
| `decodable` | `false` → audio extract fails with `VIDEO_AUDIO_CODEC_UNSUPPORTED` and a preview plays muted. Typical for AC-3, DTS, ALAC. |
| `sampleRate` / `channels` | Source track. |
| `startUs` / `durationUs` | Track timing on the video timeline (µs): from the first real sample (after the encoder priming, see [`mediaStartUs`](#createofflineaudiobufferfromvideovideo-options)) to the end the container declares. |

#### `getVideoKeyframeTimes(source, range, maxCount?)`

```ts
function getVideoKeyframeTimes(
  source: PipelineVideoBufferIdSource,
  range: { fromUs: number; toUs: number },
  maxCount?: number // default 64
): Promise<number[]>;
```

```ts
const keys = await getVideoKeyframeTimes(video, { fromUs: 0, toUs: 10_000_000 }, 256);
```

Keyframe times (µs, ascending) inside the inclusive window, at most `maxCount`. Use them for scrub marks, poster frames, or as `timesUs` for `sampling: 'times'`; raise `maxCount` for long clips. A window outside the seekable range yields fewer or no keys.

#### `releasePipelineVideoBuffer(source)`

```ts
function releasePipelineVideoBuffer(source: PipelineVideoBufferIdSource): Promise<void>;
```

```ts
await releasePipelineVideoBuffer(video);
```

Frees the buffer; the id is invalid afterwards. `destroy()` the preview players of the buffer first (see [videopreview.md](videopreview.md)).

### Probe (no buffer)

#### `probeVideoFileDuration(source)`

```ts
function probeVideoFileDuration(source: FileSource): Promise<VideoFileDurationProbe | null>;
```

```ts
const probe = await probeVideoFileDuration({ kind: 'fs', path: '/tmp/clip.mp4' }); // { durationUs, isExact }
```

The duration from the container metadata, without opening a buffer or decoding. Use it for lists and pickers. `isExact` is `true` for a stream / format duration and `false` when it is estimated from the frame count or bitrate × file size. Resolves `null` when the duration cannot be read.

#### `probeVideoFileContainer(source)`

```ts
function probeVideoFileContainer(source: FileSource): Promise<VideoFileContainerProbe | null>;
```

```ts
const probe = await probeVideoFileContainer({ kind: 'fs', path: '/tmp/clip.webm' }); // { inputFormatName: 'matroska,webm', codecName: 'vp9', … }
```

Container and codecs from the file content (the extension is not used). Use it to check a file before opening it, or to compare the content with the file name in your app — the SDK does not. A codec the buffer cannot open (VP8, AV1, …) is still reported here; `createOfflineVideoBufferFromFile` then rejects with `VIDEO_CODEC_UNSUPPORTED`. Resolves `null` on failure; a string path rejects with `VIDEO_INVALID_ARGUMENT`.

| Field | Meaning |
| --- | --- |
| `inputFormatName` | FFmpeg demuxer name, e.g. `mov,mp4,…` / `matroska,webm`. |
| `codecName` | Primary **video** codec (`h264`, `hevc`, `vp9`, …). |
| `codedWidth` / `codedHeight` | Coded frame size of the video stream. |
| `audioCodecName` | Present when a primary audio track exists (`aac`, `opus`, …). |

#### `probeVideo(source)`

```ts
function probeVideo(source: FileSource): Promise<VideoProbe>;
```

```ts
const p = await probeVideo({ kind: 'fs', path: '/tmp/portrait.mov' }); // { displayWidth: 1080, displayHeight: 1920, rotation: 90, color: { curve: 'sdr', … }, … }
```

What a player sees of the file, without opening a buffer: the **upright** size (`displayWidth` / `displayHeight`: the coded size with the rotation applied), the clockwise `rotation` (0, 90, 180 or 270; the one the export applies) and the declared colour. Use it to choose a canvas or an export dynamic range before the clip is opened. Unlike `probeVideoFileContainer` it rejects on failure (`VIDEO_CONTAINER_UNSUPPORTED`, `VIDEO_NO_VIDEO_TRACK`, `VIDEO_FILE_CORRUPT`).

| `color` field | Meaning |
| --- | --- |
| `primaries`, `transfer`, `matrix` | ITU-T H.273 codes, from the container's colour tags, else the H.264 / HEVC stream. |
| `range` | `0` unspecified, `1` limited, `2` full. |
| `curve` | How the compositor reads the clip: `sdr`, `hlg`, `pq`, `appleLog`, `log` or `unknown` (see [Colour](#colour-hdr-log-and-luts)). |
| `bitDepth` | Bits per sample. |
| `dolbyVision` | `{ profile, level, compatibility }` of a Dolby Vision stream. |
| `masteringDisplay` / `contentLight` | Static HDR metadata (`{ maxLuminance, minLuminance }` / `{ maxCll, maxFall }`), from the container, the HEVC configuration or the first frame. |

#### `getExportOutputSize(video, options?)`

```ts
function getExportOutputSize(
  video: OfflineVideoBufferIdSource,
  options?: Pick<ExportVideoOptions, 'maxSide' | 'canvas'>
): Promise<ExportOutputSize>; // { width, height }
```

```ts
const { width, height } = await getExportOutputSize(video, { maxSide: 1280 });
```

The size of the file `exportVideo` writes with the same `maxSide` and `canvas` (and of a still or thumbnail at that `maxSide`): the canvas, or the clip's upright size, scaled so that its longest side is at most `maxSide` (never enlarged), each side even and at least 2. Use it to lay out a player or to check an export's `report.width` / `report.height`.

It does not ask the encoders. An encoder has its own size limits; an export larger than every encoder of `codec` accepts fails with `VIDEO_ENCODER_UNAVAILABLE` (with `dynamicRange: 'keepHdr'`: `VIDEO_HDR_EXPORT_UNSUPPORTED`), and the message names the limit (for example `unsupported-stream: <encoder> max-width 640>512`). Lower `maxSide` or choose `h264`.

#### `getHdrExportSupport()`

```ts
function getHdrExportSupport(): Promise<HdrExportSupport>;
```

```ts
const s = await getHdrExportSupport(); // { hlg, pq, dolbyVision, hlgEncoder, pqEncoder, reason }
```

What `dynamicRange: 'keepHdr'` can write on this device. Call it before offering an HDR export: a `false` here is the `VIDEO_HDR_EXPORT_UNSUPPORTED` an export would give.

| Field | Meaning |
| --- | --- |
| `hlg` / `pq` | An HLG / PQ export is possible. |
| `dolbyVision` | `dolbyVision: 'regenerate'` is possible (Apple only). |
| `hlgEncoder` / `pqEncoder` | The HEVC encoder that export would use (they can differ); `''` when the format is not possible. |
| `reason` | Why a format is not possible. |

HDR support reasons and video export report strings preserve control characters through JSON escaping.

An Android encoder that declares 10-bit HEVC but writes 8 bits is found by the export, which then fails with `VIDEO_HDR_EXPORT_UNSUPPORTED`; from then on `getHdrExportSupport()` and the export leave that encoder out for the rest of the app's run.

#### `getMaxConcurrentVideoDecoders(stream?)` / `getVideoDecoderBudget(stream?)`

```ts
function getMaxConcurrentVideoDecoders(stream?: VideoDecodeStream): Promise<number>;
function getVideoDecoderBudget(stream?: VideoDecodeStream): Promise<VideoDecoderBudget>;
// VideoDecodeStream = { codec?: 'h264' | 'hevc' | 'vp9' | 'av1'; width?; height?; fps? }
```

```ts
const n = await getMaxConcurrentVideoDecoders({ codec: 'h264', width: 1280, height: 720, fps: 30 });
```

How many videos of a stream (default H.264 1280×720 at 30 fps) this device decodes at once: the videos a composition can show together (the clip's segment plus video layers). Use it to plan layouts such as grids or picture in picture; a composition over the count fails with `VIDEO_DECODER_BUDGET_EXCEEDED` (see [Decoder budget for compositions](#decoder-budget-for-compositions)).

`getVideoDecoderBudget` gives the parts:

| Field | Meaning |
| --- | --- |
| `max` | `getMaxConcurrentVideoDecoders`: hardware + software, within the memory budget (at least 1). |
| `hardware` | Hardware decoders: the platform's instances, and the rate its best decoder sustains at that size over the stream's frame rate. |
| `software` | FFmpeg decoders of that size, by CPU cores. |
| `byMemory` / `bytesPerDecoder` / `memoryBudgetBytes` | Decoders of that size the memory budget holds, and the numbers behind it. |
| `limitedBy` | `hardware+software`, `memory` or `minimum`. |
| `capacity` | What the platform declares (`{ present, instances, fps, source }`). |

### Offline buffer

#### `createOfflineVideoBufferFromFile(source, options?)`

```ts
function createOfflineVideoBufferFromFile(
  source: FileSource,
  options?: CreateOfflineVideoBufferFromFileOptions // { decodePolicy? }
): Promise<OfflineVideoBufferRef>;
```

```ts
const video = await createOfflineVideoBufferFromFile({ kind: 'fs', path: '/tmp/clip.mp4' });
```

Opens a video file as an offline buffer. Do it once per clip and pass the ref to every later call. It indexes the file but decodes no pixels; it needs FFmpeg. `source` is a `FileSource` ([fileio.md](fileio.md)), the same resolver as audio, image and PDF; a string path rejects with `VIDEO_INVALID_ARGUMENT`. `decodePolicy` overrides the [codec policy](codecs.md) for this buffer.

| Kind | How the file is opened |
| --- | --- |
| `fs` / `app` (`cache`, `files`, …) / `pad` / iOS `appBundle` / iOS `securityScoped` | Direct path. |
| Android `app` + `apkAsset` | An APK entry has no file descriptor: copied to `<cache>/fileio_apkasset/…` on first open; later opens are a cache hit. |
| Android `contentUri` with a file descriptor | Opened through the descriptor (seekable). |
| Android `contentUri` stream (no descriptor) | Copied to `<cache>/fileio_nofd/<sha256>` on first open; later opens of the same URI are a cache hit. Unpinned copies follow the [fileio_nofd policy](fileio.md#configurefileiooptions) (default 512 MiB / 24 h). |

Rejects with `VIDEO_FFMPEG_DISABLED`, `VIDEO_CONTAINER_UNSUPPORTED`, `VIDEO_NO_VIDEO_TRACK`, `VIDEO_CODEC_UNSUPPORTED`, `VIDEO_FILE_CORRUPT`, `VIDEO_DECODER_UNAVAILABLE` or `VIDEO_SW_DECODER_DISABLED` (see [Error codes](#error-codes)).

**Returns** (`OfflineVideoBufferRef`)

| Field | Meaning |
| --- | --- |
| `bufferId` | Branded id (`vid_off_…`). Pass the **ref** into other APIs. |
| `info` | `OfflineVideoBufferInfo` (`kind`, `frameCount`, seek window, `audio`), as `getPipelineVideoBufferInfo` returns it. |

### Conversion: Video buffer --> Image buffer

#### `createOfflineImageBufferFromVideo(video, options?)`

```ts
function createOfflineImageBufferFromVideo(
  video: OfflineVideoBufferIdSource,
  options?: CreateOfflineImageBufferFromVideoOptions
): Promise<OfflineImageBufferRef>;
```

```ts
const images = await createOfflineImageBufferFromVideo(video, { sampling: 'fps', fps: 2, maxSide: 1280 });
```

Copies sampled frames into an [offline ImageBuffer](imagebuffer-offline.md), the input of OCR and other image models. Each frame carries `source: { videoBufferId, ptsUs, frameIndex }`, so OCR spans get the frame's time (`TextSpatialSpan.ptsUs`). It runs on the CPU; for a picture to show or share use `exportVideoFrame`. Release the result with `releasePipelineImageBuffer` from `react-native-sherpa-onnx/imagebuffer`.

Rejects with `VIDEO_BUFFER_INVALID_STATE` (recording live buffer), `VIDEO_DECODER_BUSY`, `VIDEO_DECODER_UNAVAILABLE`, `VIDEO_MEMORY_BUDGET_EXCEEDED` (see [Budgets](#budgets)) or `VIDEO_CANCELLED`.

**`options.sampling`**

| Value | Extra fields | Frames taken |
| --- | --- | --- |
| `'all'` (default) | — | Every decoded frame. |
| `'keyframes'` | — | Keyframes only. |
| `'fps'` | `fps` (required) | About `fps` frames per second of **video time**. |
| `'uniform'` | `uniformCount` (required) | `uniformCount` frames spread across the duration. |
| `'times'` | `timesUs` (required) | The nearest frame at each time (µs). |

**`options`** (`CreateOfflineImageBufferFromVideoOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `maxSide` | no cap (`0`) | Longest side of the RGB copy; bounds OCR work and RAM. |
| `decodePolicy` | the buffer's | Decoder [policy](codecs.md) for this call. |
| `onProgress` | — | `{ percent, completed, total, ptsUs }`, see [JS Events](#js-events). |
| `signal` | — | Abort → `VIDEO_CANCELLED`. |

### Conversion: Video buffer --> Audio buffer

#### `createOfflineAudioBufferFromVideo(video, options?)`

```ts
function createOfflineAudioBufferFromVideo(
  video: OfflineVideoBufferIdSource,
  options?: CreateOfflineAudioBufferFromVideoOptions
): Promise<VideoAudioExtractResult>;
```

```ts
const { audio, mediaStartUs } = await createOfflineAudioBufferFromVideo(video, { targetSampleRateHz: 16000 });
```

Decodes the audio track into an [offline AudioBuffer](audiobuffer-offline.md) for STT, alignment or enhancement. Needs FFmpeg. A recording live buffer rejects with `VIDEO_BUFFER_INVALID_STATE` (use [`createLiveAudioBufferFromLiveVideo`](videobuffer-streaming.md)); no audio track → `VIDEO_NO_AUDIO_TRACK`; `info.audio.decodable === false` → `VIDEO_AUDIO_CODEC_UNSUPPORTED`. A preview plays the track on its own; it does not play through this AudioBuffer.

**`options`** (`CreateOfflineAudioBufferFromVideoOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `targetSampleRateHz` | `16000` | Output rate: omitted → 16 kHz (the STT default), `0` → the source rate, `> 0` → that rate. |
| `fromUs` | `0` | Start of the range on the **video** timeline (µs, `>= 0`). |
| `toUs` | end of the track | End of the range (µs, exclusive, `> fromUs`). |
| `onProgress` | — | `{ percent, decodedUs }`, see [JS Events](#js-events). |
| `signal` | — | Abort → `VIDEO_CANCELLED`. |

**Returns** (`VideoAudioExtractResult`)

| Field | Meaning |
| --- | --- |
| `audio` | Offline AudioBuffer ref. Its `info.storageKind` is `ram` or `mmap` on both platforms. Release with `releasePipelineAudioBuffer`. |
| `mediaStartUs` | Video-timeline time of PCM sample 0 (µs), see below. Add it to times of the audio to place them on the video. |
| `sourceCodec` / `sourceSampleRate` / `sourceChannels` | The container track before resampling. |

`mediaStartUs`:

- The encoder priming the container declares is not sound and is dropped: an MP4 edit list, else an iTunSMPB tag (AAC, MP3), and the Opus pre-skip / Matroska codec delay. A clip that declares no priming starts at its first packet; nothing is guessed from the codec.
- It is the time of the first real sample, the start of a late audio track, or `fromUs`. A range that starts before the first real sample starts at that sample (`mediaStartUs` 0, not the priming before it). The track info's `audio.startUs` is the same time.
- A whole-track extract ends where the container declares the track ends.
- A finished live buffer that dropped its first audio (ring-only or `maxDuration` retention) holds its audio from its oldest packet: the extract starts there and `mediaStartUs` is that packet's time; a range that ends before it rejects with `VIDEO_FRAME_EVICTED`.

### Render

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
```

Writes one still as an image file ([fileio](fileio.md)): a poster frame, a share image, the picture under the playhead. It is rendered on the GPU compositor, upright (rotation and mirror applied) and at `maxSide`. For ML input frames use `createOfflineImageBufferFromVideo`, which stays on the CPU.

- **Without a composition**, `ptsUs` is a time of the clip and the still is its nearest frame. Outside the clip → `VIDEO_FRAME_OUT_OF_RANGE`.
- **With a composition** (`segments` or `fromUs` / `toUs`, `overlays`, `texts`, `layers`), `ptsUs` is a time on the **output** timeline and the still is the frame an `exportVideo` with the same options shows there: a blank is black, overlays and texts are drawn on top. Outside the output → `VIDEO_FRAME_OUT_OF_RANGE`.

```ts
// The frame at 1.2 s of the cut, with its caption image.
await exportVideoFrame(video, 1_200_000, { kind: 'fs', path: '/tmp/still.png' }, {
  format: 'png',
  segments: [{ fromUs: 20_000_000, toUs: 30_000_000 }, { blankUs: 2_000_000 }],
  overlays: [{ image: { kind: 'fs', path: '/tmp/caption.png' }, fromUs: 1_000_000, toUs: 3_500_000, x: 0.1, y: 0.8, w: 0.8, h: 0.12 }],
});
```

Rejects with `VIDEO_DECODER_BUSY`, `VIDEO_DECODER_UNAVAILABLE` or `VIDEO_GPU_UNAVAILABLE`. When the GPU refuses the work (iOS with the app in the background) it fails with `VIDEO_GPU_UNAVAILABLE` instead of returning an empty picture; render it again once the app is active. The same holds for `renderVideoThumbnails`.

**`options`** (`ExportVideoFrameOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `format` | `'jpeg'` | `'jpeg'` \| `'png'` \| `'webp'` \| `'heic'`. WebP / HEIC follow the [imagebuffer-offline.md](imagebuffer-offline.md) encode rules. |
| `quality` | encoder default | JPEG / WebP / HEIC quality. |
| `maxSide` | no cap | Longest side of the still; it is rendered at that size. |
| `segments`, `fromUs` / `toUs`, `overlays`, `texts`, `layers` | — | The composition, as for `exportVideo`; `ptsUs` is then an output time. |
| `canvas`, `fit`, `crop` | — | The [canvas and framing](#canvas-and-framing); the still has the canvas size (`maxSide` applies). |
| `colorOverride`, `lut` | — | The [colour looks](#colour-hdr-log-and-luts); a still is SDR. |
| `decodePolicy` | `preferHardware` | Decoder policy, as for `exportVideo`. |
| `encodePolicy` | `preferHardware` | Image encoder policy, as for `exportOfflineImageBufferFrame`. |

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
// <OfflineImageBufferFrameView buffer={strip.image} frameIndex={i} />
```

Thumbnails for a timeline or scrubber, kept native in one image buffer (frame `i` is the thumbnail of `timesUs[i]`); show them with `OfflineImageBufferFrameView` and release `strip.image` with `releasePipelineImageBuffer`. Each thumbnail is the frame an export of the same composition shows at that time (the rule of `exportVideoFrame`); without a composition the times are clip times. Overlays and texts are not drawn on thumbnails. Ask for the times in playback order: one decode session serves the whole batch and reads forward.

Rejects with `VIDEO_FRAME_OUT_OF_RANGE` (a time outside the clip / composition), `VIDEO_GPU_UNAVAILABLE`, or `VIDEO_DECODER_BUSY` at once, without waiting. A preview keeps its decoder for as long as it plays, so on a device with one software decode slot thumbnails of a clip that only the software decoder reads fail while a preview of it plays: render the strip before the preview opens, or once it is paused or destroyed.

**`options`** (`RenderVideoThumbnailsOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `maxSide` | `160` | Longest side of each thumbnail; `0` renders at the export's size. |
| `segments`, `fromUs` / `toUs` | — | The composition, as for `exportVideo`; the times are then output times. |
| `canvas`, `fit`, `crop` | — | The [canvas and framing](#canvas-and-framing); a thumbnail has the canvas aspect at `maxSide`, its blur scaled with it. |
| `layers` | — | The [layers](#layers-several-videos-and-still-images), as for `exportVideo`. |
| `colorOverride`, `lut` | — | The [colour looks](#colour-hdr-log-and-luts). |
| `decodePolicy` | `preferHardware` | Decoder policy, as for `exportVideo`. |

**Returns** (`RenderVideoThumbnailsResult`): `image` (the `OfflineImageBufferRef`), `width` / `height`, `frames[i]` (`{ timeUs, outPtsUs, sourceFrameIndex, sourcePtsUs }`: the output frame's time and the source frame it shows; `sourceFrameIndex` -1 for a blank), `renderer`, `decodePath` and `renderMs` (the batch's wall time in milliseconds, including fractional milliseconds when measured).

#### `exportVideo(video, output, format, options?)`

```ts
function exportVideo(
  video: OfflineVideoBufferIdSource,
  output: FileDestination,
  format: VideoExportContainer, // 'mp4' | 'mov' | 'mkv' | 'webm'
  options?: ExportVideoOptions
): Promise<ExportVideoResult>; // ResolvedFileRef & { report? }
```

```ts
const file = await exportVideo(video, { kind: 'fs', path: '/tmp/out.mp4' }, 'mp4');
```

Writes a video file: a trimmed or re-encoded clip, a cut of several ranges, a vertical version on a canvas, a picture with layers, captions and a mixed sound. The picture is rendered on the GPU compositor and always re-encoded (no packet-copy remux); the buffer is not changed. Recording live buffer → `VIDEO_BUFFER_INVALID_STATE`; no GPU → `VIDEO_GPU_UNAVAILABLE`; FFmpeg compiled out → `VIDEO_FFMPEG_DISABLED`.

The output timeline starts at 0. It is built from [segments of the clip and blanks](#segments-blanks-and-seams), placed on a [canvas](#canvas-and-framing), with [layers](#layers-several-videos-and-still-images), [overlay images](#overlays), [texts](#texts-and-captions) and [subtitle tracks](#subtitle-tracks), the [sound](#sound-of-an-export) from the clip, an AudioBuffer or a mix, and [colour looks](#colour-hdr-log-and-luts):

```ts
const file = await exportVideo(video, { kind: 'fs', path: '/tmp/cut.mp4' }, 'mp4', {
  // 0:20–0:30, 2 s of black, then 0:00–0:05 of the clip: 17 s of output.
  segments: [
    { fromUs: 20_000_000, toUs: 30_000_000 },
    { blankUs: 2_000_000 },
    { fromUs: 0, toUs: 5_000_000 },
  ],
  // Sound for the whole output (sample 0 = output time 0).
  audio: { source: 'buffer', buffer: mixed },
  // A caption image over the bottom of the frame from 1.0 s to 3.5 s of the output.
  overlays: [
    { image: { kind: 'fs', path: '/tmp/caption-1.png' }, fromUs: 1_000_000, toUs: 3_500_000, x: 0.1, y: 0.8, w: 0.8, h: 0.12 },
  ],
  onProgress: (e) => console.log(e.phase, e.percent),
});
console.log(file.path, file.report?.width, file.report?.height);
```

A failed or cancelled export (`VIDEO_CANCELLED` included) leaves **no file** at the output path. Export errors: missing encoder → `VIDEO_ENCODER_UNAVAILABLE` / `VIDEO_CODEC_UNSUPPORTED`; slots full → `VIDEO_ENCODER_BUSY` / `VIDEO_DECODER_BUSY`; decode cache over budget → `VIDEO_MEMORY_BUDGET_EXCEEDED`; an overlay that cannot be decoded → `VIDEO_INVALID_ARGUMENT`.

**`options`** (`ExportVideoOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `codec` | `'h264'` | `'h264'` \| `'hevc'` \| `'vp9'`. `'vp9'` only with `'webm'` or `'mkv'`; `webm` with the default `h264` writes H.264 in a WebM shell. |
| `bitrate` | `2_000_000` | Video bitrate (bits/s). |
| `fromUs` / `toUs` | seekable start / end | One range `[fromUs, toUs)` of the clip (µs), cut in whole frames like a [segment](#segments-blanks-and-seams). `toUs` must be `> fromUs` when both are set. Not together with `segments`. On a finished live buffer that dropped its start, the range starts at `seekableStartUs`; a `fromUs` before it, or a `toUs` at or before it, rejects with `VIDEO_FRAME_EVICTED`. |
| `segments` | — | `ExportVideoSegment[]` placed back to back: clip ranges, blanks, other videos and stills. See [Segments, blanks and seams](#segments-blanks-and-seams). |
| `maxSide` | no cap (`0`) | Longest-side cap before encode; applies to the canvas when there is one. See `getExportOutputSize`. |
| `canvas` | — | `{ width, height, background? }`, see [Canvas and framing](#canvas-and-framing). Without it the output has the clip's upright size. |
| `fit` / `crop` | `'fill'` once a canvas or crop is set | How the clip meets the canvas and which part of it shows; the defaults of every clip segment (`segments[].fit` / `segments[].crop` override them). |
| `layers` | — | `ExportVideoLayer[]` over the segments, see [Layers](#layers-several-videos-and-still-images). |
| `overlays` | — | `ExportVideoOverlay[]`, see [Overlays](#overlays). |
| `texts` | — | `VideoText[]`, see [Texts and captions](#texts-and-captions). |
| `textTracks` | — | `ExportVideoTextTrack[]`, see [Subtitle tracks](#subtitle-tracks). |
| `audio` | `{ source: 'track' }` | The sound, see [Sound of an export](#sound-of-an-export). |
| `dynamicRange` | `'sdr'` | `'sdr'`: HDR and Log clips tone mapped to 8-bit BT.709. `'keepHdr'`: 10-bit HEVC HLG / PQ, see [Colour](#colour-hdr-log-and-luts). |
| `hdrFormat` | the main clip's | `keepHdr`: `'hlg'` or `'pq'` (HLG for Apple Log and Dolby Vision 8.4). |
| `dolbyVision` | `'drop'` | `'regenerate'`: Dolby Vision 8.4 from the picture (keep-HDR HLG, Apple). |
| `colorOverride` / `lut` | — | The colour look of every clip segment (`segments[].colorOverride` / `segments[].lut` override it, `lut: null` removes it; layers carry their own). |
| `decodePolicy` / `encodePolicy` | `preferHardware` | Decoder / encoder [policy](codecs.md) for this export. |
| `background` | — | iOS 26+: `{ identifier, title?, subtitle? }`, see [iOS background](#ios-background). |
| `onProgress` | — | `ExportVideoProgress`, see [Progress and cancel](#progress-and-cancel). |
| `signal` | — | Abort → `VIDEO_CANCELLED`. |

**Returns** (`ExportVideoResult`): the written file (`ResolvedFileRef`) and `report` (`ExportVideoReport`): the renderer and how frames reached it (`renderer`, `decodePath`, `encoderInput`), the colour description written (`color`, `colorPlan`, `dynamicRange`, `bitDepth`, `dolbyVision`, HDR metadata), `width` / `height`, `durationUs`, `frames`, the video decoders open at once (`decoders`), the times the export paused (`pauses`) and wall-clock readouts (`videoMs`, `renderMs`, …).

---

## Composition

The description `exportVideo` takes; `exportVideoFrame`, `renderVideoThumbnails` and the [preview](videopreview.md) take the same fields and show the same picture.

```mermaid
flowchart LR
  S["segments: clip ranges, blanks,<br/>other videos, stills"] --> P[picture per output frame]
  C["canvas, fit, crop"] --> P
  L["layers by z"] --> P
  O["overlays, then texts"] --> P
  K["colorOverride, lut, dynamicRange"] --> P
  P --> E[encoder]
  A["sound: clip track, AudioBuffer or mix"] --> M[container mp4 / mov / mkv / webm]
  E --> M
  T["textTracks"] --> M
```

### Segments, blanks and seams

`segments` are placed back to back in their order; the output length is the sum of their lengths.

| Segment | Fields | Meaning |
| --- | --- | --- |
| Clip range | `{ fromUs, toUs, fit?, crop?, colorOverride?, lut? }` | A range of the clip (µs). Any order, repeats allowed; clamped to the clip; a range outside the clip → `VIDEO_INVALID_ARGUMENT`; a range that starts before the `seekableStartUs` of a live buffer that dropped its start → `VIDEO_FRAME_EVICTED`. |
| Blank | `{ blankUs }` | A gap of black picture for `blankUs` µs (≥ 1). |
| Other video | `{ fromUs, toUs, source: { video }, … }` | A range of another video (times on that video), see [Layers, several videos and still images](#layers-several-videos-and-still-images). |
| Still image | `{ durationUs, source: { image }, fit?, crop? }` | An image for `durationUs`, timed like a blank and silent. |

**Seams.** Every segment lasts whole frames, and the next one starts where those frames end:

- A range keeps the source frames whose midpoint (`ptsUs` + half a frame) lies in `[fromUs, toUs)`, so it holds `toUs - fromUs` rounded to whole frames, and two ranges that share a boundary hold every frame exactly once. A range shorter than one frame keeps the frame at `fromUs`.
- On the output timeline a range lasts from its first kept frame to the end of its last kept frame. Its sound is cut at the same edges, so picture and sound stay aligned at every seam.
- A blank is black frames at the output size and frame rate: frame k is in the blank when its midpoint is before `blankUs`, and a blank holds at least one frame.
- Overlays, texts, `textTracks` cues and a `buffer` or `mix` sound are timed on this output timeline.

```mermaid
flowchart LR
  A["range [0, 1.01 s)<br/>frames 0–29"] --> B["output 0 – 1.0 s"]
  C["range [3.0 s, 3.51 s)<br/>frames 90–104"] --> D["output 1.0 – 1.5 s"]
  E["blank 0.26 s at 30 fps<br/>8 frames"] --> F["output 1.5 – 1.7667 s"]
```

**Blanks.** A blank can sit anywhere: at the start, between ranges, at the end, or alone, which gives a black picture for a sound-only export. It is black in the clip's colour range (or the canvas colour, see below), needs no decoder, and counts for progress like clip time. Overlays and cues show on it as on the clip. The sound in a blank:

| `audio` | In the blank |
| --- | --- |
| `{ source: 'track' }` | Silence (the clip's track has nothing there). |
| `{ source: 'buffer' }` / `{ mix }` | The buffer or mix plays on: it covers the whole output timeline. |
| `{ source: 'none' }` | No audio stream. |

### Canvas and framing

`canvas` sets the size of the file and what fills it where the picture does not; `fit` and `crop` place the clip on it, per segment. The rotation and mirror of the clip are applied first, so they work on the upright picture (a phone video recorded in portrait is a portrait picture).

```ts
// A landscape clip as a vertical video: the whole picture over a blurred copy of itself,
// then a zoomed range filling the frame.
await exportVideo(video, { kind: 'fs', path: '/tmp/vertical.mp4' }, 'mp4', {
  canvas: { width: 1080, height: 1920, background: { blur: { radius: 0.04 } } },
  fit: 'fit',
  segments: [
    { fromUs: 0, toUs: 2_000_000 },
    { fromUs: 2_000_000, toUs: 4_000_000, fit: 'fill', crop: { x: 0.3, zoom: 1.6 } },
  ],
});
```

| Option | Meaning |
| --- | --- |
| `canvas.width` / `height` | The output size in pixels (each 1..16384, made even; `maxSide` then scales both). Presets are plain numbers: 9:16 1080×1920, 1:1 1080×1080, 4:5 1080×1350, 16:9 1920×1080. |
| `canvas.background` | `{ blur: { radius } }`: a blurred copy of the same frame covers the canvas where the picture does not (`radius` is the blur as a fraction of the canvas's shorter side, 0..0.25, so it looks the same at any `maxSide`). `{ color }`: a solid colour (`'#rgb'` or `'#rrggbb'`, no alpha); the default is black. Blanks are always the colour. |
| `fit: 'fill'` | The picture covers the canvas and the overflow is cropped (the picture's centre stays). |
| `fit: 'fit'` | The whole picture is drawn inside the canvas, centred; the background shows around it. |
| `crop: { x, y, zoom }` | Zooms into the picture: the visible window is `1 / zoom` (1..32) of the picture (`fill`: of the canvas-aspect window) centred on (`x`, `y`) in `0..1` of the picture (default `0.5`), and never leaves it. With `fit` the zoomed window goes where the whole picture would. |

### Layers, several videos and still images

A composition can show other files than the exported clip:

- **`segments[].source`**: a segment of another video (`{ fromUs, toUs, source: { video } }`, times on that video) or a still image (`{ durationUs, source: { image } }`). They meet the frame like the clip's segments (`fit`, `crop`; default `fill`) and take the clip's frame rate.
- **`layers`**: videos or images drawn over the segments for `[fromUs, toUs)` of the output (`ExportVideoLayer`):

| Field | Meaning |
| --- | --- |
| `source` | `{ video }` or `{ image }`. |
| `fromUs` / `toUs` | Output time the layer shows. |
| `box` | `{ cx, cy, w, rotation? }`: centre and width in fractions of the frame; the height follows the shown picture. |
| `sourceRect` | `{ x, y, w, h }`: the part of the picture shown, corner and size as fractions of the picture. Segments zoom with `crop { x, y, zoom }` instead. |
| `shape` / `cornerRadius` | `'rect'` \| `'round'` \| `'circle'` (anti-aliased; a straight `rect` sits on whole pixels, so tiles meet without a seam); `cornerRadius` as a fraction of the box's shorter side. |
| `border` | `{ width, color }`, `width` as a fraction of the frame's shorter side. |
| `opacity`, `z` | `z` is an integer; equal `z` keeps the list order. |
| `sourceInUs`, `volume` | Videos: the layer's start in its source, and its sound level (`0` = silent). |
| `colorOverride`, `lut` | The layer's own colour look. |

- **Order:** the segment's picture, then the layers by `z`, then `overlays`, then `texts`: captions are above every layer.
- **Time:** output time t shows the layer frame nearest to `sourceInUs + (t - fromUs)`, so a 24 or 60 fps layer on a 30 fps output shows the right frames; past its last frame the last one stays.
- **Sound:** with `audio: { source: 'track' }` the sound has every segment's sound from its own file and every video layer's sound at its `volume`. Images, and `audio: { mix }` / `{ buffer }` exports, take no layer sound.
- **Sources:** a `{ video }` is a `FileSource` (opened for the call; only the concrete kinds `fs`, `app`, `contentUri`, `securityScoped` and `pad`: a `kind: 'auto'` source or an object without a known `kind` rejects with `VIDEO_INVALID_ARGUMENT`, the same for an `{ image }` source and a LUT `source`) or an offline VideoBuffer you opened. One VideoBuffer cannot be shown twice at the same time (give the second use its own `FileSource`), and a layer cannot be the exported clip's own buffer. Images (JPEG, PNG, HEIC, WebP, …) are decoded with their EXIF orientation applied, at most the frame's longer side.
- **Layouts** (side by side, grids, picture in picture) are boxes the app computes.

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

Each video decodes in a session of its own, open from shortly before its first frame to its last, so videos that follow each other share the device's decoders. A hardware decoder that fails midstream hands over once to the software decoder. How many videos may show at once is the [decoder budget](#decoder-budget-for-compositions); a composition that needs more fails with `VIDEO_DECODER_BUDGET_EXCEEDED` before its first frame.

### Overlays

`overlays` (`ExportVideoOverlay[]`) blend images into the picture, for example pre-rendered captions: `{ image, fromUs, toUs, x, y, w, h, opacity? }`. `image` is a `FileSource` (PNG keeps alpha; JPEG, BMP, TGA). Times are on the **output** timeline, `[fromUs, toUs)`. `x`, `y`, `w`, `h` are fractions (`0..1`) of the output frame; the image is scaled into that rectangle, so render it at that pixel size for the sharpest result. Later entries draw on top.

On iOS, cached stream copies for composition images, overlays, fonts and LUTs become eligible for cache eviction when the export or still render finishes.

### Texts and captions

`texts` (`VideoText[]`) draws text and captions into the picture, laid out by the platform's text engine on the native side, never in JS. The same description goes to the preview (`texts`) and `exportVideoFrame`, so the preview shows what the export burns in. Times are on the output timeline.

```ts
await exportVideo(video, dest, 'mp4', {
  texts: [
    {
      text: 'Every spoken word lights up',
      fromUs: 1_000_000,
      toUs: 4_000_000,
      style: {
        size: 0.06, // of the frame's short side
        weight: 700,
        color: '#ffffff',
        shadow: { dy: 0.05, blur: 0.05 },
        box: { color: '#0000009e', padding: 0.4, radius: 0.25 },
      },
      position: { x: 0.5, y: 0.85 }, // fractions of the frame; the block's centre
      maxWidth: 0.8,
      words: [{ fromUs: 1_000_000, toUs: 1_600_000 } /* one per word */],
      highlight: { color: '#0a0a0a', box: { color: '#30d158' } },
    },
  ],
});
```

| Field | Meaning |
| --- | --- |
| `text`, `fromUs`, `toUs` | The text (`\n` breaks a line; emoji, right-to-left and mixed scripts work), visible for `fromUs <= t < toUs`. |
| `style.fontFamily` / `fontFile` | An installed family (an unknown name falls back to the system font), or a font file (TTF / OTF; any local `FileSource` in an export, `{ kind: 'fs', path }` in a preview). Missing glyphs come from the system's font fallback. |
| `style.weight`, `italic`, `size`, `color`, `align` | CSS weight 100..900; `size` is a fraction of the frame's **short side**; `align` is `left` / `center` / `right`, also for right-to-left text. Defaults: 400, upright, 0.05, `#ffffff`, `center`. |
| `style.stroke` | `{ width, color }`: an outline; `width` is the thickness outside the glyph, a fraction of the font size. |
| `style.shadow` | `{ dx, dy, blur, color }` as fractions of the font size; one shadow for the whole text (stroke included). |
| `style.box` | `{ color, padding, radius }`: a box behind the text block; padding and radius as fractions of the font size. |
| `position`, `anchor`, `maxWidth`, `scale`, `opacity` | `position` is where the block's `anchor` (default its centre) sits, fractions of the frame (default `{ x: 0.5, y: 0.85 }`); `maxWidth` is the widest block (box included) as a fraction of the frame width (default 0.9); `scale` multiplies size, padding and width; `opacity` multiplies the alpha. |
| `words`, `highlight` | `words[i] = { fromUs, toUs }` times the i-th whitespace-separated word (or give `utf16Start` / `utf16End` on every word); `highlight = { color?, box? }` paints the word active at time `t` in `color` and / or on a box. |

**Colours** are hex strings (`#rgb`, `#rgba`, `#rrggbb`, `#rrggbbaa`) in sRGB, the one colour grammar of the SDK (also layer borders, the canvas background and peaks images; those last two take no alpha). An invalid colour fails the call with `VIDEO_INVALID_ARGUMENT` (`VIDEO_PREVIEW_INVALID_ARGUMENT` for a preview) naming the field.

Text is SDR graphics: on SDR output its colours are literal sRGB, on an HDR output it sits at graphics white (203 cd/m², BT.2408). Platforms differ only by their fonts and text engines, not by the description.

Limits and errors:

- A text is limited to a 4096 px font (`size` × the short side × `scale`) and a bitmap of at most 4096 px per side and 8 Mpx (a long line, a big size or `scale`): above that the call fails at once with `VIDEO_INVALID_ARGUMENT` naming the text (`texts[i]`).
- An invalid description or an unreadable font file → `VIDEO_INVALID_ARGUMENT` before the export starts; a platform without a text engine, or one that fails on a text → `VIDEO_COMPOSE_TEXT_FAILED`.
- The shadow of a colour emoji is coloured on Android. A highlight box with a translucent colour doubles its alpha where two neighbouring words' boxes overlap (use an opaque colour, or a padding below half the word gap).

### Subtitle tracks

`textTracks` (`ExportVideoTextTrack[]`) write switchable subtitle streams, one per language: `{ cues: [{ fromUs, toUs, text }], language?, title?, default?, codec? }`. Cues are on the **output** timeline, `\n` is a line break.

- Codec by container: mp4 / mov → `mov_text`; mkv → `subrip` (or `ass` / `webvtt`); webm → `webvtt`.
- `language` is ISO 639-2 (`deu`, `eng`); mov stores the bibliographic form (`ger`). At most one track is `default`.
- Cues past the end are dropped; in mp4 / mov overlapping cues end where the next starts.
- Needs an FFmpeg build with the subtitle encoders (the SDK prebuilts have them), else `VIDEO_ENCODER_UNAVAILABLE`.

Where they show: AVFoundation players (iOS, macOS) list mp4 and mov tracks as subtitle options with their language, and iOS Photos shows a Captions button. In mp4 AVFoundation also offers a "Forced" variant of each track and starts with forced-only subtitles, so the subtitles appear once the viewer picks a language; in mov the `default` track shows right away. mkv / webm need a Matroska-capable player.

### Sound of an export

| `audio` | Sound |
| --- | --- |
| `{ source: 'track' }` (default) | The clip's sound, cut like the picture (silence where the track has none, e.g. late audio), plus segment and layer sound of other videos (see [Layers](#layers-several-videos-and-still-images)). |
| `{ source: 'none' }` | Video only. |
| `{ source: 'buffer', buffer }` | A **mono or stereo offline** AudioBuffer, frame 0 = output time 0, cut or padded with silence to the output length. A live buffer must be finalized and transferred first. |
| `{ mix }` (or `{ source: 'mix', mix }`) | A `MixPlan` or an `AudioMixer` from `react-native-sherpa-onnx/audiomix` ([audiomix.md](audiomix.md)), time 0 = output time 0, cut or padded like a buffer; a plan gets a mixer for this export only. |

- The codec follows the container: **mp4 / mov → AAC** (at the source rate when AAC supports it, else 48 kHz), **mkv / webm → Opus** (48 kHz). Mono stays mono, stereo stays stereo.
- All sound sources follow the mixer's frame rule ([audiomix.md](audiomix.md)). Each keeps its time against the first kept frame: sound that starts later (late audio, or a finished live buffer whose sound starts a little after its oldest frame) follows silence up to its start.
- A clip without an audio track gives a video-only file.

### Colour: HDR, Log and LUTs

An export is **SDR by default**: HDR (HLG, PQ, Dolby Vision 8.4 read as its HLG base) and Apple Log clips are tone mapped to 8-bit BT.709, the same picture as in the preview, stills and thumbnails. `dynamicRange: 'keepHdr'` writes HDR instead: 10-bit HEVC Main10, BT.2020, HLG or PQ (`hdrFormat`, default the main clip's own).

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
  L --> T[tone map<br/>BT.2390]
  T --> G[gamut<br/>BT.2020 to BT.709]
  G --> E[encode the output transfer]
  O[colorOverride] -.-> D
```

- **Tone map.** The same on both platforms: BT.2390, from the source's peak (PQ: its content light or mastering display, else 1000 cd/m²; HLG: 1000 cd/m²) to 203 cd/m² reference white (BT.2408) for SDR, or 1000 cd/m² for keep-HDR HLG. Colours inside BT.709 stay as they are; colours outside move towards the grey of their own luminance until they fit.
- **Keep HDR.** HLG and PQ are tagged in the stream and the container; PQ also writes the mastering display and the content light level. `keepHdr` needs `codec: 'hevc'`. Android needs a 10-bit HEVC encoder that supports HDR editing (for HLG on Android 15 HLG editing is enough); iOS uses VideoToolbox HEVC Main10. Without one the export fails with `VIDEO_HDR_EXPORT_UNSUPPORTED` instead of writing SDR. Check with [`getHdrExportSupport()`](#gethdrexportsupport).
- **Dolby Vision.** A source's Dolby Vision metadata is dropped and its base layer is shown (profile 5, which has no compatible base, is refused). `dolbyVision: 'regenerate'` with keep-HDR HLG writes Dolby Vision 8.4 derived from the picture (iOS 18 / macOS 15; `getHdrExportSupport().dolbyVision`); with `hdrFormat: 'pq'` it fails with `VIDEO_INVALID_ARGUMENT`.
- **Log.** Apple Log is decoded with Apple's published curve and rendered like HLG. Apple Log 2 and Samsung Log are read as `curve: 'log'`: shown as stored, for the maker's LUT with `inputSpace: 'source'` (the SDK has no built-in curve for them). Log footage tagged as Rec.709 takes `colorOverride: { curve: 'log' }`.
- **`colorOverride`** (`{ curve?, primaries? }`) replaces what the file says, for wrongly tagged clips.
- **LUTs** (`VideoLut`). `.cube` files, 1D, 3D or both (3D up to 65³, `DOMAIN_MIN` / `DOMAIN_MAX` and Resolve's input ranges), applied on the GPU. `inputSpace` is what the LUT reads: `rec709` (default: the picture rendered to SDR first; with keep-HDR the result is lifted back to the source's peak, then tone mapped to the output's peak where that is lower), `appleLog`, `linear` (BT.709 linear light, 1.0 = 203 cd/m²) or `source` (the stored signal). `strength` (0..1) blends it with the picture without it. The SDK bundles no looks. A file that does not parse fails with `VIDEO_INVALID_ARGUMENT` and its line number.
- **Report.** `report.dynamicRange` (`sdr`, `hlg`, `pq`), `bitDepth`, `dolbyVision` (`none` or `8.4`) and the HDR metadata written.

Overlays and texts are SDR graphics; in a keep-HDR export they are placed at 203 cd/m².

**Colour description.** Every export writes its full colour description, in the video stream and in the container (`report.color`). It says what the pixels were converted to:

- fields the source tags keep their values (primaries, transfer, matrix);
- a field the source leaves unspecified is the one the clip was read with: BT.601 below 720 lines, BT.709 from 720 lines up, with the matching primaries and transfer;
- the range is the range of the decoded frames; blanks are black in it.

Some Android encoders convert RGB to YUV with BT.601 whatever they are told; the SDK detects that and tags the file as it was converted, so a BT.709 source can come out tagged SMPTE 170M (BT.601). A player that reads the tags shows the source's colours. HDR and Log sources are tone mapped to SDR unless the export keeps HDR. mov's colour atom has no range field.

### Progress and cancel

`onProgress` receives `ExportVideoProgress` (`{ percent, encodedUs, phase }`). `percent` runs from 0 to 100 over the whole export and never goes back; 100 comes once, after the file is complete (on Android also after the copy to a `contentUri` destination). Events are sent only when the percent or the phase changes.

| `phase` | What happens |
| --- | --- |
| `audio` | Decoding the clip's sound for the exported ranges (only with `audio: { source: 'track' }`). |
| `video` | Encoding the picture; the sound is encoded alongside. `encodedUs` is the output time written. |
| `finishing` | Writing the end of the file (and copying it to its destination). |
| `paused` | iOS: the app left the foreground; the export waits for the GPU. |
| `resumed` | iOS: the export goes on (or starts over once, see [iOS background](#ios-background)). |

`signal` aborts with `VIDEO_CANCELLED`; the abort takes effect promptly, also while a decoder is slow. A cancelled export leaves no file.

### iOS background

iOS runs no GPU work in the background. When the app leaves the foreground the export finishes the frames in flight, reports `paused` and waits; when the app is active again it reports `resumed` and goes on. If the system took the GPU or a codec session away mid-frame, the export starts over once from the beginning (`resumed`; the partial file is removed).

To keep exporting in the background, pass `background: { identifier, title, subtitle? }`: on iOS 26+ the export runs as a `BGContinuedProcessingTask` that shows its progress, with GPU resources where the device supports them. `identifier` must be listed in the app's Info.plist under `BGTaskSchedulerPermittedIdentifiers` (a wildcard like `com.example.app.export.*` is fine); two exports at once need two identifiers. When the system takes the task back, the export pauses until the app is active again. On Android the export goes on in the background.

---

## Formats

FFmpeg demuxes the container; pixels use the shared codec layer ([codecs.md](codecs.md)). Files are recognised by their content, not their extension (`probeVideoFileContainer`).

| | Import | Export (`exportVideo`) |
| --- | --- | --- |
| **Containers** | MP4 / MOV / M4V / 3GP; MKV / WebM | `'mp4'` \| `'mov'` \| `'mkv'` \| `'webm'` |
| **Video codecs** | **H.264**, **HEVC**, **VP9** | `'h264'` (default) \| `'hevc'` \| `'vp9'` (platform encoder if present, else bundled `libvpx-vp9`) |
| **Audio** | AAC, MP3, Opus, Vorbis, FLAC, pcm_s16le, pcm_f32le (`decodable: true`) | mp4 / mov → AAC; mkv / webm → Opus. No track → video-only |
| **Else** | Other video codecs (VP8, AV1, …) → `VIDEO_CODEC_UNSUPPORTED`. No video stream → `VIDEO_NO_VIDEO_TRACK`; other containers → `VIDEO_CONTAINER_UNSUPPORTED` | `codec: 'vp9'` needs `webm` / `mkv`; `webm` + `h264` is an H.264 WebM shell. `'mov'` needs the `mov` muxer in the FFmpeg build (the SDK prebuilts have it), else `VIDEO_ENCODE_FAILED`. |

| Audio in the container | |
| --- | --- |
| AAC, MP3, Opus, Vorbis, FLAC, pcm_s16le, pcm_f32le | `decodable: true`: extract and preview |
| AC-3 and anything else | extract → `VIDEO_AUDIO_CODEC_UNSUPPORTED`; a preview plays muted (`unsupportedCodec`) |

Outputs: audio extract → float32 `OfflineAudioBuffer`; `createOfflineImageBufferFromVideo` → RGB frames (converted with the stream's colour matrix and range); `exportVideoFrame` → `jpeg` \| `png` \| `webp` \| `heic` (encode policy in [imagebuffer-offline.md](imagebuffer-offline.md)); `exportVideo` → a re-encoded file.

Out of scope: AVI, MPEG-TS, FLV, AV1 / VP8 decode or encode, bundled software H.264 / HEVC **encoders**, packet-copy remux. Bundled software H.264 / HEVC **decode** is the opt-in `ffmpeg-vsw` variant. VP9 software decode is in the default FFmpeg; VP9 software encode needs `libvpx-vp9` (else `VIDEO_SW_ENCODER_DISABLED`).

## JS Events

Offline video buffers have **no subscribe API**: open, sampling, extract and export are one-shot calls. Create-time callbacks exist on image sampling, audio extract and clip export:

| Callback / control | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `{ percent, completed, total, ptsUs }` | during `createOfflineImageBufferFromVideo` | `completed` / `total` count the selected frames copied; `ptsUs` is the last copied frame. An empty window emits `{ percent: 100, completed: 0, total: 0, ptsUs: 0 }` once. |
| `onProgress` | `{ percent, decodedUs }` | during `createOfflineAudioBufferFromVideo` | `decodedUs` is the audio time decoded from the start of the track (µs), not a video time. |
| `onProgress` | `ExportVideoProgress` (`{ percent, encodedUs, phase }`) | during `exportVideo` | `encodedUs` is the output time written; phases in [Progress and cancel](#progress-and-cancel). |
| `signal` | `AbortSignal` | caller aborts | rejects with `VIDEO_CANCELLED` |

```ts
const controller = new AbortController();
const images = await createOfflineImageBufferFromVideo(video, {
  sampling: 'fps',
  fps: 2,
  onProgress: (e) => console.log(e.percent, e.completed, e.total, e.ptsUs),
  signal: controller.signal,
});
// controller.abort();
```

Live ingest and ring events: [videobuffer-streaming.md — JS Events](videobuffer-streaming.md#js-events). Preview playback events: [videopreview.md](videopreview.md) (`player.addListener`).

---

## Types and constants

```ts
import type {
  OfflineVideoBufferRef, // created offline buffer ref { info, bufferId }
  OfflineVideoBufferInfo, // metadata (kind 'offlineVideoBuffer', state 'immutable', frameCount, seek window, audio)
  OfflineVideoBufferHandle, // branded string id (vid_off_…)
  OfflineVideoBufferIdSource, // ref / handle / id, or a finished live ref / handle
  PipelineVideoBufferIdSource, // offline or live (recording / finished)
  PipelineVideoBufferInfo, // OfflineVideoBufferInfo | LiveVideoBufferInfo
  PipelineVideoBufferKind, // 'offlineVideoBuffer' | 'liveVideoBuffer'
  LiveVideoBufferFinishedRef, // a finished live buffer, accepted by every offline API
  VideoAudioTrackInfo, // { codec, decodable, sampleRate, channels, startUs, durationUs }
  CreateOfflineVideoBufferFromFileOptions, // { decodePolicy? }
  VideoFileDurationProbe, // { durationUs, isExact }
  VideoFileContainerProbe, // { inputFormatName, codecName, codedWidth, codedHeight, audioCodecName? }
  VideoProbe, // probeVideo: { displayWidth, displayHeight, rotation, color, codedWidth, codedHeight }
  VideoProbeColor, // { primaries, transfer, matrix, range, curve, bitDepth, dolbyVision?, masteringDisplay?, contentLight? }
  VideoColorCurve, // 'sdr' | 'hlg' | 'pq' | 'appleLog' | 'log' | 'unknown'
  ExportOutputSize, // { width, height } from getExportOutputSize
  HdrExportSupport, // { hlg, pq, dolbyVision, hlgEncoder, pqEncoder, reason }
  VideoDecodeStream, // { codec?, width?, height?, fps? } for the decoder budget
  VideoDecoderBudget, // { max, hardware, software, byMemory, bytesPerDecoder, memoryBudgetBytes, limitedBy, capacity }
  CreateOfflineImageBufferFromVideoOptions, // sampling, fps, uniformCount, timesUs, maxSide, decodePolicy, onProgress, signal
  CreateOfflineAudioBufferFromVideoOptions, // targetSampleRateHz, fromUs, toUs, onProgress, signal
  VideoAudioExtractResult, // { audio, mediaStartUs, sourceCodec, sourceSampleRate, sourceChannels }
  ExportVideoFrameOptions, // format, quality, maxSide, composition fields, decodePolicy, encodePolicy
  RenderVideoThumbnailsOptions, // maxSide, composition fields, decodePolicy
  RenderVideoThumbnailsResult, // { image, width, height, frames, renderer, decodePath, renderMs }
  VideoThumbnailFrame, // { timeUs, outPtsUs, sourceFrameIndex, sourcePtsUs }
  VideoExportContainer, // 'mp4' | 'mov' | 'mkv' | 'webm'
  VideoExportCodec, // 'h264' | 'hevc' | 'vp9'
  ExportVideoOptions, // every exportVideo option
  ExportVideoResult, // ResolvedFileRef & { report? }
  ExportVideoReport, // renderer, decode path, colour written, size, frames, decoders, pauses, wall-clock readouts
  ExportVideoProgress, // { percent, encodedUs, phase }
  ExportVideoPhase, // 'audio' | 'video' | 'finishing' | 'paused' | 'resumed'
  ExportVideoSegment, // ExportVideoClipSegment | ExportVideoBlankSegment | ExportVideoStillSegment
  ExportVideoClipSegment, // { fromUs, toUs, source?, fit?, crop?, colorOverride?, lut? }
  ExportVideoBlankSegment, // { blankUs }
  ExportVideoStillSegment, // { durationUs, source: { image }, fit?, crop? }
  ExportVideoVideoSource, // { video: FileSource | OfflineVideoBufferIdSource }
  ExportVideoImageSource, // { image: FileSource }
  ExportVideoCanvas, // { width, height, background? }
  ExportVideoCanvasBackground, // { blur: { radius } } | { color }
  ExportVideoFit, // 'fill' | 'fit'
  ExportVideoCrop, // { x?, y?, zoom }
  ExportVideoLayer, // { source, fromUs, toUs, box, sourceRect?, shape?, cornerRadius?, border?, opacity?, z?, sourceInUs?, volume?, colorOverride?, lut? }
  ExportVideoLayerBox, // { cx, cy, w, rotation? }
  ExportVideoSourceRect, // { x, y, w, h }
  ExportVideoOverlay, // { image, fromUs, toUs, x, y, w, h, opacity? }
  ExportVideoAudio, // { source: 'track' } | { source: 'none' } | { source: 'buffer', buffer } | { source?: 'mix', mix }
  ExportVideoTextTrack, // { cues, language?, title?, default?, codec? }
  ExportVideoTextCue, // { fromUs, toUs, text }
  ExportVideoTextCodec, // 'mov_text' | 'subrip' | 'ass' | 'webvtt'
  VideoText, // { text, fromUs, toUs, style?, position?, anchor?, maxWidth?, scale?, opacity?, words?, highlight? }
  VideoTextStyle, // { fontFamily?, fontFile?, weight?, italic?, size?, color?, stroke?, shadow?, box?, align? }
  VideoTextAlign, // 'left' | 'center' | 'right'
  VideoTextStroke, // { width?, color? }
  VideoTextShadow, // { dx?, dy?, blur?, color? }
  VideoTextBox, // { color?, padding?, radius? }
  VideoTextWord, // { fromUs, toUs, utf16Start?, utf16End? }
  VideoTextHighlight, // { color?, box? }
  VideoDynamicRange, // 'sdr' | 'keepHdr'
  VideoColorOverride, // { curve?, primaries? }
  VideoLut, // { source, strength?, inputSpace? }
  VideoColorLook, // { colorOverride?, lut? } of an export, segment or layer
  VideoBufferErrorCodeValue, // union of the VideoBufferErrorCode values
} from 'react-native-sherpa-onnx/videobuffer';

import { VideoBufferErrorCode } from 'react-native-sherpa-onnx/videobuffer'; // runtime constants for error-code checks
```

Live buffer types (`LiveVideoBufferRef`, `LiveVideoBufferInfo`, `VideoRetention`, …): [videobuffer-streaming.md](videobuffer-streaming.md#types-and-constants).

---

## Budgets

The SDK caps **decoded pixels** and **concurrent codec sessions**, so a clip job fails with a `VIDEO_…` code instead of taking the process down. Both depend on the device **RAM class**; `getCodecInfo()` from `react-native-sherpa-onnx/codec` reports `ramClass` and the slots' `max` / `inUse`.

| Cap | What it limits | How it is set | Exhausted code |
| --- | --- | --- | --- |
| **Decoded-frame memory** | Cached decoded frames across **all** open video buffers | From the device RAM class; not configurable. | `VIDEO_MEMORY_BUDGET_EXCEEDED` |
| **Codec slots** | Concurrent decode, display and encode sessions | From the same RAM class, overridable with [`configureCodecs({ budgets })`](codecs.md) **1–4** | `VIDEO_DECODER_BUSY` / `VIDEO_ENCODER_BUSY` / `VIDEO_PREVIEW_DECODER_BUSY` |

These codes appear on pixel work: `createOfflineImageBufferFromVideo`, `exportVideoFrame`, `renderVideoThumbnails`, `exportVideo` and the preview. `createOfflineVideoBufferFromFile` only opens the file; audio extract uses neither cap.

How much you can do at once depends on **device RAM**, **how many video / image buffers you still hold**, **how large you decode** (`maxSide`, `'all'` vs `'fps'` / `'keyframes'`) and **how many jobs run in parallel**.

### Decoded-frame memory

Shared across every open video buffer:

| RAM class | Device RAM | Decoded-frame cap |
| --- | --- | --- |
| `low` | ≤ 3 GiB | 24 MiB |
| `mid` | ≤ 6 GiB | 48 MiB |
| `high` | ≤ 12 GiB | 96 MiB |
| `veryHigh` | > 12 GiB | 160 MiB |

Over the cap → `VIDEO_MEMORY_BUDGET_EXCEEDED`. Typical triggers: several clips left open, full-resolution copies, or parallel image-from-video / `exportVideo`. `maxSide` and a sparser `sampling` keep a job smaller. An [ImageBuffer](imagebuffer-offline.md) from a clip is extra memory until `releasePipelineImageBuffer`; the video side stays until `releasePipelineVideoBuffer`. Live recording uses a separate per-buffer ring (`ringMs`), see [videobuffer-streaming.md](videobuffer-streaming.md).

When the OS signals memory pressure, the SDK drops the decoded frames no call is using (on a critical signal also the decode sessions and idle decoders) and reports it with `onMemoryPressure` from `react-native-sherpa-onnx/memory` — see [memory-pressure.md](memory-pressure.md).

### Codec slots

How many decode / preview / encode sessions may run at once. Defaults follow the RAM class:

| RAM class | `hwVideoDecode` | `hwVideoDisplay` | `hwVideoEncode` | `swVideoDecode` |
| --- | --- | --- | --- | --- |
| `low` / `mid` | 1 | 1 | 1 | 1 |
| `high` | 2 | 1 | 1 | 2 |
| `veryHigh` | 2 | 1 | 2 | 2 |

```ts
import { configureCodecs } from 'react-native-sherpa-onnx/codec';
await configureCodecs({ budgets: { hwVideoDecode: 2, hwVideoDisplay: 1 } });
```

`configureCodecs` changes a slot within **1–4**; it does not raise the decoded-frame cap. Preview uses `hwVideoDisplay`; image-from-video, stills, thumbnails and export use `hwVideoDecode`. A full slot → `VIDEO_DECODER_BUSY` / `VIDEO_ENCODER_BUSY` / `VIDEO_PREVIEW_DECODER_BUSY`: wait, or run one job at a time. No decoder for the policy → `VIDEO_DECODER_UNAVAILABLE` / `VIDEO_ENCODER_UNAVAILABLE`: change the policy, do not retry the same call.

### Decoder budget for compositions

A composition with layers or segments of other videos decodes every video in a session of its own, under one budget shared by every export, still, thumbnail batch and preview that runs at the same time:

1. **Hardware** decoders, while the device sustains the combined frame rate and its instances last;
2. then **software** decoders, up to a count by CPU cores (fewer for larger frames, none at 4K);
3. all within a **memory** budget by RAM class.

`getMaxConcurrentVideoDecoders` / `getVideoDecoderBudget` report the result for a stream. The composition's sources share one codec slot of their class, so the slots above do not limit them. Compositions planned at the same time cannot both take the last decoders. A clip alone (a plain preview, an export, a still, thumbnails) is one decoder that never fails the plan, but it is counted while it runs. Over the budget → `VIDEO_DECODER_BUDGET_EXCEEDED`, with what the composition needs and what the device runs:

```
VIDEO_DECODER_BUDGET_EXCEEDED: the composition decodes 9 videos at once (output frame 0, source 8 h264 1280x720@30); this device runs 8 such decoders at once (getMaxConcurrentVideoDecoders: 6 hardware, 2 software, 9 by memory)
```

The preview keeps each video of its composition open for the whole composition (the export opens them in turn), so a preview holds at most `getMaxConcurrentVideoDecoders` videos in all; `updateComposition` refuses a composition over that with the same error.

The reported count is what the device sustains at full frame rate without dropped frames in a preview; one more is refused. An export with three 720p layers takes about 200 % of the time of the clip alone.

### If a budget code is thrown

Errors carry the code in `error.code` (the message starts with it). The message of an unavailable decoder or encoder names the reason (`CodecUnavailableReason`: `not-present`, `configure-failed`, `os-too-old`, `unsupported-stream`, …) and, for `os-too-old` and `unsupported-stream`, each codec with what rejected it (`os-too-old: vt.sw h264 encode needs iOS 17.4`) — see [codecs.md](codecs.md).

| Code | Means | What to do |
| --- | --- | --- |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | A new decoded / RGB frame does not fit, also after evicting this buffer's unused frames. Usually too many open clips, full-resolution copies, or parallel exports. | `releasePipelineVideoBuffer` / `releasePipelineImageBuffer` work you are done with. Lower `maxSide`. Sample `'fps'` / `'keyframes'` instead of `'all'`. Run **one** image-from-video or `exportVideo` at a time. Retry **once** after releasing, not in a loop. |
| `VIDEO_DECODER_BUSY` | A decoder exists; the slot cap is full (`inUse === max`). | Serialize decode / export. Wait for the `slotFreed` codec event. Optionally raise `budgets` (1–4). |
| `VIDEO_DECODER_UNAVAILABLE` | No usable decoder for the resolved policy. | Do not retry the same policy. The default `preferHardware` already falls back to platform software; strict `hardware` on a software-only device keeps failing. Bundled FFmpeg software decode needs the `ffmpeg-vsw` variant. |
| `VIDEO_ENCODER_BUSY` | An encoder exists; the encode slot is full. | Serialize `exportVideo`. Wait for `slotFreed` on `hwVideoEncode`. |
| `VIDEO_ENCODER_UNAVAILABLE` | No usable encoder for `codec` / policy, or the output is larger than the encoders take. | Check `codec`, `encodePolicy` and `maxSide`. Do not retry the same call. |
| `VIDEO_PREVIEW_DECODER_BUSY` | Every display decoder slot a preview's view may use is taken. | Destroy the other preview, or raise `hwVideoDisplay` (1–4). The view attaches by itself when a slot frees; `play()` rejects until then. A preview without a view plays its sound. |
| `VIDEO_DECODE_FAILED` / `VIDEO_ENCODE_FAILED` | A session failed mid-stream (bad frame, encoder out of memory, mux). On iOS a decoder session lost in the background is opened again once; only one lost again right after reports `VIDEO_DECODE_FAILED`. | Not a budget miss. Releasing other work can help a single retry; looping the same call does not. |

```ts
import { subscribeCodecEvents } from 'react-native-sherpa-onnx/codec';

const video = await createOfflineVideoBufferFromFile(source);
try {
  const images = await createOfflineImageBufferFromVideo(video, { sampling: 'fps', fps: 2, maxSide: 1280 });
  await releasePipelineImageBuffer(images);
} catch (e) {
  const code = (e as { code?: string }).code;
  if (code === 'VIDEO_MEMORY_BUDGET_EXCEEDED') {
    // release other clips, lower maxSide, retry once
  } else if (code === 'VIDEO_DECODER_BUSY') {
    // slot full: wait for slotFreed, or run this job later
  } else if (code === 'VIDEO_DECODER_UNAVAILABLE') {
    // no usable decoder for this policy: do not retry the same call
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

Rejections are an `Error` whose `code` is the `VIDEO_…` code, from JS checks and native code alike (the message starts with `VIDEO_…: `). `VideoBufferErrorCode` holds these codes for checks (`error.code === VideoBufferErrorCode.BUFFER_NOT_FOUND`); its keys are the code without the `VIDEO_` prefix. Budget codes: [Budgets](#budgets).

| Code | Typical cause |
| --- | --- |
| `VIDEO_INVALID_ARGUMENT` | Malformed id, `FileSource` (a layer or colour LUT source must be a concrete kind, never `auto`), `fromUs` / `toUs`, sampling fields, composition fields, colour string, text, LUT file. |
| `VIDEO_BUFFER_NOT_FOUND` | Released or unknown id. |
| `VIDEO_BUFFER_INVALID_STATE` | Extract / export / still / thumbnails on a **recording** live buffer, or a composition source that is still recording: finish the live buffer first. |
| `VIDEO_FFMPEG_DISABLED` | File open, probe, audio extract, or `exportVideo` mux with FFmpeg compiled out. |
| `VIDEO_DURATION_UNKNOWN` | The duration could not be read or estimated (`probeVideoFileDuration` resolves `null`). |
| `VIDEO_CONTAINER_UNSUPPORTED` | Container not supported (see [Formats](#formats)). |
| `VIDEO_NO_VIDEO_TRACK` | Audio-only file. |
| `VIDEO_NO_AUDIO_TRACK` | Audio extract, but the clip has no audio. |
| `VIDEO_CODEC_UNSUPPORTED` | Video codec not H.264 / HEVC / VP9, or no usable decoder / encoder for the resolved policy. |
| `VIDEO_AUDIO_CODEC_UNSUPPORTED` | Audio codec not in the SDK FFmpeg build. |
| `VIDEO_AUDIO_DECODE_FAILED` | Audio extract produced no PCM in the range, or a decode error. |
| `VIDEO_FRAME_OUT_OF_RANGE` | `ptsUs` / `timesUs` outside the clip or the composition. |
| `VIDEO_FRAME_EVICTED` | A range of a finished live buffer before the frames or audio it still holds (see `seekableStartUs`). |
| `VIDEO_FILE_CORRUPT` | Demux or index failed. |
| `VIDEO_DECODE_FAILED` | Decode error on a frame. |
| `VIDEO_DECODER_BUSY` | Decode slot full. See [Budgets](#budgets). |
| `VIDEO_DECODER_UNAVAILABLE` | No usable decoder for the resolved policy. See [Budgets](#budgets). |
| `VIDEO_DECODER_BUDGET_EXCEEDED` | A composition shows more videos at once than the device decodes. See [Decoder budget for compositions](#decoder-budget-for-compositions). |
| `VIDEO_SW_DECODER_DISABLED` | Bundled software decode requested, but the `ffmpeg-vsw` variant is not present. |
| `VIDEO_SW_ENCODER_DISABLED` | VP9 software encode requested, but `libvpx-vp9` is not present. |
| `VIDEO_ENCODER_BUSY` | Encode slot full. See [Budgets](#budgets). |
| `VIDEO_ENCODER_UNAVAILABLE` | No usable encoder for the requested `codec` / policy / size, or no subtitle encoder for `textTracks`. See [Budgets](#budgets). |
| `VIDEO_ENCODE_FAILED` | Encode or mux error during `exportVideo`. |
| `VIDEO_HDR_EXPORT_UNSUPPORTED` | `dynamicRange: 'keepHdr'` (or `dolbyVision: 'regenerate'`) without an encoder that writes it. See `getHdrExportSupport()`. |
| `VIDEO_GPU_UNAVAILABLE` | No GPU compositor (no OpenGL ES 3.0 / Metal device), or the GPU refused the work (iOS in the background: a still or thumbnails). Exports, stills, thumbnails and composition previews need it. |
| `VIDEO_COMPOSE_TEXT_FAILED` | The platform text engine is missing or failed on one of the `texts`: change or drop the texts. |
| `VIDEO_COMPOSE_INTERNAL_ERROR` | A compositor or encoder invariant failed. An SDK bug: report it with the message; running the export again may work. |
| `VIDEO_INTERNAL_ERROR` | An internal native failure outside the compositor. An SDK bug: report it with the message. |
| `VIDEO_CANCELLED` | `signal` aborted image-from-video, audio extract or `exportVideo` (`name: 'AbortError'`). |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | Decode / RGB copy over the decoded-frame cap. See [Budgets](#budgets). |

Live-buffer codes: [videobuffer-streaming.md](videobuffer-streaming.md#error-codes). Preview codes (`VIDEO_PREVIEW_…`): [videopreview.md](videopreview.md).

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
- [Codec policies](codecs.md) (slot budgets, `slotFreed`)
- [Memory pressure](memory-pressure.md)
- [Disabling FFmpeg](disable-ffmpeg.md)

## Use case examples

<details>
<summary>OCR a clip at 2 fps and keep the frame times</summary>

```ts
const video = await createOfflineVideoBufferFromFile({ kind: 'fs', path: '/tmp/clip.mp4' });
const images = await createOfflineImageBufferFromVideo(video, { sampling: 'fps', fps: 2, maxSide: 1280 });
await ocr.recognize(images, textOut, { granularity: 'line' });
// the spans in `textOut` carry ptsUs from each frame's source time
await releasePipelineImageBuffer(images);
await releasePipelineVideoBuffer(video);
```

</details>

<details>
<summary>Transcribe a time range of a clip</summary>

```ts
const { audio, mediaStartUs } = await createOfflineAudioBufferFromVideo(video, {
  targetSampleRateHz: 16000,
  fromUs: 5_000_000,
  toUs: 25_000_000,
});
await stt.transcribe(audio, textOut);
// add mediaStartUs to the token / segment times to place them on the video
await releasePipelineAudioBuffer(audio);
```

</details>

<details>
<summary>Poster frame at a keyframe</summary>

```ts
const keys = await getVideoKeyframeTimes(video, { fromUs: 0, toUs: 30_000_000 }, 64);
const poster = await exportVideoFrame(video, keys[3] ?? 0, { kind: 'fs', path: '/tmp/poster.jpg' });
```

</details>

<details>
<summary>A vertical cut with captions and a mixed sound</summary>

```ts
import { createAudioMixer } from 'react-native-sherpa-onnx/audiomix';

const out = { width: 1080, height: 1920 };
const segments = [
  { fromUs: 12_000_000, toUs: 20_000_000 },
  { fromUs: 45_000_000, toUs: 52_000_000 },
];
const mixer = await createAudioMixer(plan); // the clip's sound under a music bed, see audiomix.md
await exportVideo(video, { kind: 'fs', path: '/tmp/short.mp4' }, 'mp4', {
  canvas: { ...out, background: { blur: { radius: 0.04 } } },
  fit: 'fit',
  segments,
  texts: [{ text: 'Part 1', fromUs: 0, toUs: 2_000_000, style: { weight: 700 } }],
  audio: { mix: mixer },
});
await mixer.destroy();
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
