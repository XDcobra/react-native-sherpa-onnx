# Pipeline video buffers — offline (`videobuffer`)

## Introduction

**Immutable offline clips:** one file-backed video (index + on-demand HW decode). Used as input for **batch** OCR (via ImageBuffer), STT (via AudioBuffer), frame export, and [Video preview](videopreview.md).

**Import path:** `react-native-sherpa-onnx/videobuffer`

For rolling ingest (`recording` → `finished`), see [Pipeline video buffers — live / streaming](videobuffer-streaming.md). A **finished** live buffer is accepted by the offline APIs on this page.

| Constraint | Effect on API use |
| --- | --- |
| **Decode / encode tiers** | Pixels use the shared codec layer ([codecs.md](codecs.md)). Default policy `preferHardware` (platform HW, then platform SW, then opt-in bundled FFmpeg). Strict `hardware` fails when no HW session is usable. Opening the file still succeeds without a decoder. |
| **FFmpeg required to open a file** | `probeVideoFileDuration`, `probeVideoFileContainer`, `createOfflineVideoBufferFromFile`, and `exportVideo` (mux) reject with `VIDEO_FFMPEG_DISABLED` when FFmpeg is compiled out. JS probe wrappers return `null`. See [disable-ffmpeg.md](disable-ffmpeg.md). |
| **Time axis** | Video times are **microseconds** (`ptsUs`, `fromUs` / `toUs`, `timesUs`, `seekableStartUs`). Audio extract uses **milliseconds** (`rangeMs`). OCR spans use **milliseconds** (`ptsMs`, derived from the frame’s `source.ptsUs`). |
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
  getVideoBufferInfo,
  getVideoKeyframeTimes,
  probeVideoFileContainer,
  probeVideoFileDuration,
  releaseVideoBuffer,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  getOfflineImageBufferFrameInfo,
  releaseOfflineImageBuffer,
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
const info = await getVideoBufferInfo(video);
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
const frame0 = await getOfflineImageBufferFrameInfo(images.imageBufferId, 0);
console.log(frame0.source?.ptsUs, frame0.source?.frameIndex); // OCR spans get ptsMs from this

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
  rangeMs: { startMs: 0, endMs: (toUs - fromUs) / 1000 },
  onProgress: (e) => console.log(e.percent, e.decodedMs),
  signal: controller.signal,
});
console.log(extract.mediaStartMs, extract.sourceCodec, extract.audio.info.sampleRate);
// pass extract.audio into offline STT / enhancement

// Whole-clip HW transcode to a FileDestination. Always re-encodes (no packet-copy remux).
const clip = await exportVideo(
  video,
  { kind: 'fs', path: '/tmp/clip.webm' },
  'webm',
  { codec: 'h264', bitrate: 2_000_000, maxSide: 1280 }
);
console.log(clip.path);

await releaseVideoBuffer(video);
await releaseOfflineImageBuffer(images.imageBufferId);
await releasePipelineAudioBuffer(extract.audio);
```

Pattern: **open once → pass the ref/id into OCR / STT / export / preview → release**.

---

## API reference

All signatures below are exported from `react-native-sherpa-onnx/videobuffer`. Buffer arguments accept `OfflineVideoBufferIdSource` (ref, handle, finished live ref/handle, or string) unless noted.

Ref-first usage is recommended. Malformed ids reject early with `VIDEO_INVALID_ARGUMENT`.

Tables under each function are labeled **Parameters** (arguments), **`options`** (fields of the options object), or **Returns** (resolved value).

### General

#### `getVideoBufferInfo(buffer)`

```ts
function getVideoBufferInfo(
  buffer: PipelineVideoBufferIdSource
): Promise<PipelineVideoBufferInfo>;
```

```ts
const info = await getVideoBufferInfo(video);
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
//     startMs: 0,
//     durationMs: 10000,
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
| `startMs` / `durationMs` | Track timing on the video timeline: from the first real sample (after the encoder priming, see [`mediaStartMs`](#createofflineaudiobufferfromvideovideo-options)) to the end the container declares. |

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

#### `releaseVideoBuffer(buffer)`

```ts
function releaseVideoBuffer(buffer: PipelineVideoBufferIdSource): Promise<void>;
```

```ts
await releaseVideoBuffer(video);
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

A string path is rejected (`VIDEO_INVALID_ARGUMENT`). Same `FileSource` resolver as open (including `fileio_nofd` copy + unpin when the call returns).

#### `createOfflineVideoBufferFromFile(source)`

```ts
function createOfflineVideoBufferFromFile(
  source: FileSource,
  options?: { decodePolicy?: CodecPolicy }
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
//       startMs: 0,
//       durationMs: 10000,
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
| `info` | Creation snapshot (`kind`, `frameCount`, seekable window, `audio`). Same shape as `getVideoBufferInfo`. |

#### `createOfflineImageBufferFromVideo(video, options?)`

```ts
function createOfflineImageBufferFromVideo(
  video: OfflineVideoBufferIdSource,
  options?: CreateOfflineImageFromVideoOptions
): Promise<{ imageBufferId: string; frameCount: number }>;
```

```ts
const images = await createOfflineImageBufferFromVideo(video, { sampling: 'fps', fps: 2, maxSide: 1280 });
// images ≈ { imageBufferId: 'img_off_1c2d…', frameCount: 20 }
```

Copies sampled frames into an [offline ImageBuffer](imagebuffer-offline.md). Pass `images.imageBufferId` to OCR / `getOfflineImageBufferFrameInfo`. Each frame may include `source: { videoBufferId, ptsUs, frameIndex }` — OCR fills `TextSpatialSpan.ptsMs` from that PTS. Accepts **offline** and **finished live**. Recording live → `VIDEO_BUFFER_INVALID_STATE`. Slot full → `VIDEO_DECODER_BUSY`. No usable decoder → `VIDEO_DECODER_UNAVAILABLE`. RGB copy over budget → `VIDEO_MEMORY_BUDGET_EXCEEDED`.

Release with `releaseOfflineImageBuffer` from `react-native-sherpa-onnx/imagebuffer`.

**`options.sampling`** (`CreateOfflineImageFromVideoOptions`)

| Value | Extra fields | Frames taken |
| --- | --- | --- |
| `'all'` (default) | — | Every decoded frame. |
| `'keyframes'` | — | Keyframes only. |
| `'fps'` | `fps` (required) | ~`fps` frames per second of **video time**. |
| `'uniform'` | `uniformCount` (required) | `uniformCount` frames spread across the duration. |
| `'times'` | `timesUs` (required) | Nearest frame at each PTS (µs). |

**`options`** (`CreateOfflineImageFromVideoOptions`)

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

Decodes the nearest frame at `ptsUs` and writes it via [fileio](fileio.md). Accepts **offline** and **finished live**. `ptsUs` outside the clip → `VIDEO_FRAME_OUT_OF_RANGE`. Slot full → `VIDEO_DECODER_BUSY`. No usable decoder → `VIDEO_DECODER_UNAVAILABLE`. RGB copy over budget → `VIDEO_MEMORY_BUDGET_EXCEEDED`.

**`options`** (`ExportVideoFrameOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `format` | `'jpeg'` | `'jpeg'` \| `'png'` \| `'webp'` \| `'heic'`. WebP/HEIC follow [imagebuffer-offline.md](imagebuffer-offline.md) encode rules. |
| `quality` | encoder default | JPEG/WebP/HEIC quality. |
| `maxSide` | no cap | Longest-edge cap before encode. |
| `encodePolicy` | `preferHardware` | Same cascade as `exportOfflineImageBufferFrame`. |

#### `exportVideo(video, output, format, options?)`

```ts
function exportVideo(
  video: OfflineVideoBufferIdSource,
  output: FileDestination,
  format: 'mp4' | 'mov' | 'mkv' | 'webm',
  options?: ExportVideoOptions
): Promise<ResolvedFileRef>;
```

```ts
const file = await exportVideo(video, { kind: 'fs', path: '/tmp/out.mp4' }, 'mp4');
// file ≈ { kind: 'fs', path: '/tmp/out.mp4' }
```

HW-transcodes the clip (decode NV12 → MediaCodec / VideoToolbox → FFmpeg mux). Accepts **offline** and **finished live**. Recording live → `VIDEO_BUFFER_INVALID_STATE`. The buffer is not mutated. Always transcodes (no packet-copy remux). FFmpeg compiled out → `VIDEO_FFMPEG_DISABLED` (mux only; encode stays HW).

**`format` / `options`** (`ExportVideoOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `format` | required | `'mp4'` \| `'mov'` \| `'mkv'` \| `'webm'`. Default `codec: 'h264'` still writes H.264/HEVC in a Matroska/WebM shell. Real VP9 WebM is `format: 'webm'` + `codec: 'vp9'`. |
| `codec` | `'h264'` | `'h264'` \| `'hevc'` \| `'vp9'`. `'vp9'` only with `'webm'` or `'mkv'`. |
| `bitrate` | `2_000_000` | Video encoder bitrate (bits/s). |
| `fromUs` / `toUs` | seekable start / end | Half-open range `[fromUs, toUs)` on the video timeline (µs). A source frame is in the range when its midpoint (`ptsUs` + half a frame) is, so the output holds `(toUs - fromUs)` rounded to whole frames, and two ranges that share a boundary hold every frame exactly once. A range shorter than one frame keeps the frame at `fromUs`. The output starts at time 0 with the first kept frame, and the audio is cut at the edges of those frames. `toUs` must be `> fromUs` when both are set. A finished live buffer that dropped its start (ring moved on, capped spool): without `fromUs` the range starts at `seekableStartUs`; a `fromUs` before it, or a `toUs` at or before it, rejects with `VIDEO_FRAME_EVICTED`. |
| `maxSide` | no cap (`0`) | Longest-edge cap before encode. |
| `onProgress` | — | `{ percent, encodedUs }`. |
| `signal` | — | Abort → `VIDEO_CANCELLED`. |

A failed or cancelled export (`VIDEO_CANCELLED` included) leaves **no file** at the output path: the trailer is written only for a complete export and the partial output is removed.

**Colour description.** The export describes what its pixels are. The source's description is the container's tags (mp4 / mov `colr`, Matroska `Colour`) with the H.264 / HEVC SPS VUI filling every field the container leaves unspecified (an mp4 without a `colr` box is opened without a codec probe, so the VUI is its only source); the container wins field by field. Frames reach the encoder as the decoder's NV12 (scaling and 10-bit to 8-bit narrowing included) with no change of YUV matrix or transfer curve, so the output carries the source's colour primaries, transfer and matrix field by field. A field the source leaves unspecified stays unspecified in the output; nothing is guessed from the frame size. The range is the range **the decoder delivers**, not the one the stream declares: a decoder may rescale (VideoToolbox is asked for video range, an Android decoder reports its own `color-range`), so a source tagged full range that arrives as video-range pixels is tagged limited. A source that declared no range stays untagged. To know that range the export decodes its first frame before it opens the encoder, and the encoder is configured once with that description. If the decoder falls back midstream (hardware to FFmpeg) and the new decoder delivers another range, the later frames are converted to the configured range, so the tag stays true for every frame. The description is written in the bitstream (MediaCodec `color-standard` / `color-transfer` / `color-range`, VideoToolbox colour properties, libvpx colour space and range) and in the container (mp4 / mov `colr`, Matroska / WebM `Colour`); the container always carries the exact source fields. A 10-bit HDR source decoded by FFmpeg (Android) is narrowed to 8 bit without tone mapping: the pixels keep their PQ / HLG curve, so the output keeps that transfer tag (HDR handling proper is separate). On iOS the decoder is VideoToolbox, which hands out video-range 8-bit NV12: a full-range source is described as limited, and the transfer of a 10-bit source is left unspecified. Limits of the formats: mov's `colr` atom has no range field, and a VP9 bitstream always has a range bit (limited unless the source says full), so an untagged source reads back as limited there. MediaCodec's `color-standard` is one of four (primaries, matrix) pairs (BT.709, BT.601 PAL, BT.601 NTSC, BT.2020) and an encoder writes both fields of the pair into the stream, so the key is set only when the pair is exactly what the source declared. For a matrix without primaries (or primaries without a matrix), for primaries and matrix that disagree, and for values outside the four pairs (BT.470M, SMPTE 240M, constant-luminance BT.2020) no key is set: the stream says "unspecified" instead of something the source did not say, and the exact fields reach the container only (the mp4 / mov `colr` atom is written whenever any field is specified, not only when all three are).

Audio follows the container: **mp4/mov → AAC**, **mkv/webm → Opus**. Each sound keeps its time against the first kept frame: sound that starts after it (late audio, or a finished live buffer that holds its sound from a little after its oldest frame) follows silence up to its start. No audio track → video-only file. Missing encoder → `VIDEO_ENCODER_UNAVAILABLE` / `VIDEO_CODEC_UNSUPPORTED`. Encode slot full → `VIDEO_ENCODER_BUSY`. CPU decoder busy → `VIDEO_DECODER_BUSY`. Decode cache over budget → `VIDEO_MEMORY_BUDGET_EXCEEDED`.

#### `createOfflineAudioBufferFromVideo(video, options?)`

```ts
function createOfflineAudioBufferFromVideo(
  video: OfflineVideoBufferIdSource,
  options?: CreateOfflineAudioFromVideoOptions
): Promise<VideoAudioExtractResult>;
```

```ts
const { audio, mediaStartMs } = await createOfflineAudioBufferFromVideo(video, { targetSampleRateHz: 16000 });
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
//       durationMs: 10000,
//       storageKind: 'ram',
//     },
//   },
//   mediaStartMs: 0,
//   sourceCodec: 'aac',
//   sourceSampleRate: 48000,
//   sourceChannels: 2,
// }
```

Decodes the container audio track into an [offline AudioBuffer](audiobuffer-offline.md). Needs FFmpeg. Accepts **offline** and **finished live**. Recording live → `VIDEO_BUFFER_INVALID_STATE` (use `createLiveAudioBufferFromLiveVideo`).

No audio track → `VIDEO_NO_AUDIO_TRACK`. `info.audio.decodable === false` → `VIDEO_AUDIO_CODEC_UNSUPPORTED`.

**`options`** (`CreateOfflineAudioFromVideoOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `targetSampleRateHz` omitted | `16000` | Resample to 16 kHz (STT default). |
| `targetSampleRateHz: 0` | — | Keep the source rate. |
| `targetSampleRateHz > 0` | — | Exact output rate. |
| `rangeMs` | full track | `{ startMs, endMs }` on the **video** timeline (`endMs > startMs`). |
| `onProgress` | — | `{ percent, decodedMs }`. |
| `signal` | — | Abort → `VIDEO_CANCELLED`. |

**Returns** (`VideoAudioExtractResult`)

| Field | Meaning |
| --- | --- |
| `audio` | Offline AudioBuffer ref to pass into STT / enhancement. Release with `releasePipelineAudioBuffer`. |
| `mediaStartMs` | Video-timeline time of PCM sample 0 (edit list, late audio, or `rangeMs.startMs`). The encoder priming the container declares is not sound and is dropped: an MP4 edit list (1024 samples for AAC from FFmpeg, 2112 from Apple's encoder, the MP3 encoder delay), else an iTunSMPB tag, and the Opus pre-skip / Matroska codec delay. A range that starts before the first real sample starts at that sample: for such a clip `mediaStartMs` is the time of the first sound (0), not 21 ms before it. `audio.startMs` of the track info is that time too. A clip that declares no priming (a typical phone recording) starts at its first packet; nothing is guessed from the codec. A whole-track extract ends where the container declares the track ends. A finished live buffer that dropped its first audio (a ring-only or `maxSeconds` buffer) holds its audio from its oldest packet on: the extract starts there (decoded without the packet before it), `mediaStartMs` is that packet's time, and a range that ends before it rejects with `VIDEO_FRAME_EVICTED`. |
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
| `onProgress` | `{ percent, decodedMs }` | during `createOfflineAudioBufferFromVideo` | Native channel `decodeProgress`, filtered by `operationId`. `decodedMs` is audio time decoded, not video PTS. |
| `onProgress` | `{ percent, encodedUs }` | during `exportVideo` | Same native channel `decodeProgress`. `encodedUs` is last encoded video PTS. |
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
  onProgress: (e) => console.log(e.percent, e.decodedMs),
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
| `VideoAudioTrackInfo` | `codec`, `decodable`, `sampleRate`, `channels`, `startMs`, `durationMs`. |
| `CreateOfflineImageFromVideoOptions` | `sampling`, `fps`, `uniformCount`, `timesUs`, `maxSide`, `onProgress`, `signal`. |
| `ExportVideoFrameOptions` | `format`, `maxSide`, `quality`, `encodePolicy`. |
| `ExportVideoOptions` | `codec`, `bitrate`, `fromUs`, `toUs`, `maxSide`, `onProgress`, `signal`. |
| `CreateOfflineAudioFromVideoOptions` | `targetSampleRateHz`, `rangeMs`, `onProgress`, `signal`. |
| `VideoAudioExtractResult` | `{ audio, mediaStartMs, sourceCodec, sourceSampleRate, sourceChannels }`. |
| `VideoFileDurationProbe` | `{ durationUs, isExact }` from `probeVideoFileDuration`. |
| `VideoFileContainerProbe` | `{ inputFormatName, codecName, codedWidth, codedHeight, audioCodecName? }`. |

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

Over the cap → `VIDEO_MEMORY_BUDGET_EXCEEDED`. Typical triggers: several clips left open, full-resolution copies, or parallel image-from-video / `exportVideo`. `maxSide` and a sparser `sampling` keep a job smaller. An [ImageBuffer](imagebuffer-offline.md) from a clip is extra memory until `releaseOfflineImageBuffer`; the video side stays until `releaseVideoBuffer`.

Live recording uses a separate per-buffer ring (`ringSeconds`) — see [videobuffer-streaming.md](videobuffer-streaming.md).

### Codec slots

How many decode / preview / encode sessions may run at once. Defaults follow the same RAM class:

| RAM class | `hwVideoDecode` | `hwVideoDisplay` | `hwVideoEncode` | `swVideoDecode` |
| --- | --- | --- | --- | --- |
| `low` / `mid` | 1 | 1 | 1 | 1 |
| `high` | 2 | 1 | 1 | 2 |
| `veryHigh` | 2 | 1 | 2 | 2 |

`configureCodecs({ budgets: { hwVideoDecode: 2 } })` changes a slot in **1–4**. That does not raise the decoded-frame MiB cap. Preview uses `hwVideoDisplay`; OCR, image-from-video, and export decode use `hwVideoDecode`. A full slot → `VIDEO_DECODER_BUSY` / `VIDEO_ENCODER_BUSY` / `VIDEO_PREVIEW_DECODER_BUSY`: wait or run one job at a time. No decoder for the policy → `VIDEO_DECODER_UNAVAILABLE` / `VIDEO_ENCODER_UNAVAILABLE` — change policy, do not retry the same call.

### If a budget code is thrown

JS throws `Error` with message `VIDEO_…: …`. Read the prefix. `codecReason` (`not-present`, `configure-failed`, …) is extra detail on unavailable — see [codecs.md](codecs.md).

| Code | Means | What to do |
| --- | --- | --- |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | A new decoded/RGB frame does not fit after evicting this buffer’s unpinned cache. Usually too many open clips, full-res copies, or parallel exports. | `releaseVideoBuffer` / `releaseOfflineImageBuffer` on work you are done with. Lower `maxSide`. Sample `'fps'` / `'keyframes'` instead of `'all'`. Run **one** image-from-video or `exportVideo` at a time. Retry **once** after release — not in a tight loop. |
| `VIDEO_DECODER_BUSY` | Decoder exists; SDK slot cap is full (`inUse === max`). | Serialize decode / export. Wait for `subscribeCodecEvents` `slotFreed`. Optionally raise `budgets` (still 1–4). |
| `VIDEO_DECODER_UNAVAILABLE` | No usable decoder for the resolved policy (`not-present`, `configure-failed`, `os-too-old`). | Do not retry the same policy. Default `preferHardware` already falls back to platform SW. Strict `hardware` on a SW-only device will keep failing. Bundled FFmpeg SW needs the `ffmpeg-vsw` variant. |
| `VIDEO_ENCODER_BUSY` | Encoder exists; encode slot is full. | Serialize `exportVideo`. Wait for `slotFreed` on `hwVideoEncode`. |
| `VIDEO_ENCODER_UNAVAILABLE` | No usable encoder for `codec` / policy. | Check `codec` (`h264` / `hevc`) and `encodePolicy`. Do not retry the same call. |
| `VIDEO_PREVIEW_DECODER_BUSY` | Every display decoder slot a preview's view may use is taken. | Release the other preview, or raise `hwVideoDisplay` (1–4). The view attaches by itself when a slot frees; `play()` rejects until then. A preview without a view plays its sound. |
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
  await releaseOfflineImageBuffer(images.imageBufferId);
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
  await releaseVideoBuffer(video);
}

subscribeCodecEvents((e) => {
  if (e.type === 'slotFreed') {
    // retry a queued decode / export
  }
});
```

---

## Error codes

Thrown / rejected as `VIDEO_…` (`Error` message `VIDEO_…: …`, native reject code the same). Budget codes: [Budgets](#budgets).

| Code | Typical cause |
| --- | --- |
| `VIDEO_INVALID_ARGUMENT` | Malformed id, `rangeMs`, sampling fields. |
| `VIDEO_BUFFER_NOT_FOUND` | Released or unknown id. |
| `VIDEO_BUFFER_KIND_MISMATCH` | Live recording passed where an offline/finished clip is required. |
| `VIDEO_BUFFER_INVALID_STATE` | Offline extract/export on a **recording** live buffer. |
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
| `VIDEO_SW_DECODER_DISABLED` | Bundled SW decode requested but `ffmpeg-vsw` is not present / `avcodec_find_decoder` failed. |
| `VIDEO_DECODE_FAILED` | Decode error on a frame. |
| `VIDEO_AUDIO_DECODE_FAILED` | Audio extract produced no PCM in range / decode error. |
| `VIDEO_FRAME_OUT_OF_RANGE` | `ptsUs` / `timesUs` outside the clip. |
| `VIDEO_FILE_CORRUPT` | Demux/index failed. |
| `VIDEO_CANCELLED` | `signal` aborted image-from-video, audio extract, or `exportVideo`. |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | Decode/RGB copy exceeded the process decoded-frame cap. See [Budgets](#budgets). |

Preview-only codes (`VIDEO_PREVIEW_…`) are documented in [videopreview.md](videopreview.md).

---

## See also

- [Pipeline video buffers — live / streaming](videobuffer-streaming.md)
- [Video preview](videopreview.md)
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
const page = await ocr.recognize(images.imageBufferId, textOut, { granularity: 'line' });
// spans on `textOut` include ptsMs from each frame’s source PTS
```

**STT a time range**

```ts
const { audio, mediaStartMs } = await createOfflineAudioBufferFromVideo(video, {
  targetSampleRateHz: 16000,
  rangeMs: { startMs: 5_000, endMs: 25_000 },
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
