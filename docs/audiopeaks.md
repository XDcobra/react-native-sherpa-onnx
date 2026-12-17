# Audio peaks (`react-native-sherpa-onnx/audiopeaks`)

## Introduction

`computeAudioPeaks` reads an audio source once and keeps the lowest and the highest sample per bucket: what a timeline draws as a waveform. The decode is streamed and the decoded audio is not kept, so a long file costs what its bucket count costs. The peaks stay in native memory; JavaScript gets a small description and copies slices into its own `Float32Array`, or lets native code draw them into images.

**Import path:** `react-native-sherpa-onnx/audiopeaks`

For spectrum bars and spectrograms, see [audio-visualization.md](audio-visualization.md).

---

## Concepts

| Term | What it is |
| --- | --- |
| **Bucket** | A run of frames. Bucket `i` holds the frames `[floor(i·bucketUs·rate/10⁶), floor((i+1)·bucketUs·rate/10⁶))`, counted from the first frame of the range. The last bucket may be shorter. A bucket holds at least one frame (`bucketUs · rate ≥ 10⁶`). |
| **Channels** | `1` (default) averages the channels; `2` keeps left and right (a mono source gives the same values twice). Sources with more than two channels are downmixed to two first. |
| **Layout** | `[min, max]` per output channel, bucket after bucket, as float32: `floatsPerBucket` = `channels · 2`. |
| **Sizing** | `bucketUs`: a fixed bucket length; the result grows with the source and fails with `AUDIO_PEAKS_TOO_LARGE` beyond `maxBuckets`. `buckets`: at most this many buckets; the length is chosen from the source's duration (see [Sizing by bucket count](#sizing-by-bucket-count)). |
| **Sources** | A file (any format the SDK decodes, read at its own sample rate), an offline AudioBuffer (read in place), the audio track of an offline VideoBuffer. `fromUs` / `toUs` cut a range; bucket 0 starts at `fromUs`. |
| **Memory** | The working set is the result (`workingBytes`), not the samples. With `buckets` it is fixed up front. |

```mermaid
flowchart LR
  F[File<br/>streamed decode] --> A[min / max per bucket]
  V[Video track<br/>streamed] --> A
  B[AudioBuffer<br/>read in place] --> A
  A --> S[(Native result<br/>pk_… handle)]
  S -->|small description| JS[JS]
  S -->|copyInto| Y[Float32Array<br/>reused by the drawing loop]
  S -->|renderImage| I[Image buffer<br/>one frame per tile]
```

---

## Quick start

```ts
import { computeAudioPeaks } from 'react-native-sherpa-onnx/audiopeaks';

// 800 buckets for a waveform; the length is chosen from the file.
const peaks = await computeAudioPeaks({ file: musicFile }, { buckets: 800 });
console.log(peaks.bucketCount, peaks.bucketUs, peaks.byteLength);

// One array for the drawing loop; nothing is allocated per frame.
const dest = new Float32Array(peaks.floatsPerBucket * 200);
const n = peaks.copyInto(dest, { fromBucket: 400, bucketCount: 200 });
draw(dest, n);

// A coarser level from the same result: 8 buckets merged into 1.
const overview = peaks.read({ mergeBuckets: 8 });

await peaks.destroy();
```

Pattern: **compute once → copy or draw slices while the view scrolls and zooms → destroy**.

---

## API reference

All signatures below are exported from `react-native-sherpa-onnx/audiopeaks`.

### `computeAudioPeaks(source, options)`

```ts
function computeAudioPeaks(
  source: AudioPeaksSource, // { file } | { buffer } | { video, track?: 0 }
  options: ComputeAudioPeaksOptions
): Promise<AudioPeaks>;
```

```ts
const peaks = await computeAudioPeaks({ video }, { bucketUs: 20_000, channels: 2 });
```

Computes the waveform of a source for a timeline or a scrubber. Give exactly one of `bucketUs` and `buckets`.

**`options`** (`ComputeAudioPeaksOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `bucketUs` | — | Bucket length (µs). |
| `buckets` | — | At most this many buckets over the range. |
| `channels` | `1` | `1` or `2`. |
| `fromUs` / `toUs` | `0` / the end | Range on the source timeline (µs). |
| `maxBuckets` | `4 194 304` | Largest result with `bucketUs` (32 MiB for one channel). |
| `signal` | — | `AbortSignal`: stops the decode; rejects with `AUDIO_PEAKS_CANCELLED`. |

The resolved `AudioPeaks` describes the result: `bucketCount`, `bucketUs` (the length used), `channels`, `sampleRate`, `floatsPerBucket`, `durationUs` (audio covered), `startUs` (source time of bucket 0), `byteLength` (native size), and the readouts `computeMs`, `workingBytes`, `decodedFrames`.

### `peaks.copyInto(dest, options?)`

```ts
function copyInto(dest: Float32Array, options?: CopyAudioPeaksOptions): number; // buckets written
```

```ts
const n = peaks.copyInto(dest, { fromBucket: 400, bucketCount: 200 });
```

Copies buckets into a caller-owned array without allocating, for a drawing loop that reuses one array. Returns as many buckets as asked, the peaks have and `dest` holds. `mergeBuckets` merges neighbouring buckets (min of mins, max of maxes) for a coarser zoom level without computing again.

**`options`** (`CopyAudioPeaksOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `fromBucket` | `0` | First bucket. |
| `bucketCount` | all that fit `dest` | Buckets to copy. |
| `mergeBuckets` | `1` | Buckets merged into one. |

### `peaks.read(options?)`

```ts
function read(options?: CopyAudioPeaksOptions): Float32Array;
```

```ts
const overview = peaks.read({ mergeBuckets: 8 });
```

`copyInto` into a new array, for small slices. Large or repeated reads should reuse one array with `copyInto`.

### `peaks.renderImage(options)`

```ts
function renderImage(options: RenderAudioPeaksImageOptions): Promise<AudioPeaksImages>;
```

```ts
const tiles = await peaks.renderImage({ bucketsPerImage: 100, images: 8, width: 300, height: 64 });
```

Draws the peaks natively into one offline image buffer, one RGB image per tile (frame `i` = image `i`). A timeline shows a tile with `OfflineImageBufferFrameView` (`frameIndex` = tile), the same view that shows thumbnails, so scrolling needs no JavaScript per frame. Each pixel column takes the min / max of its buckets; with two channels left is drawn above right. Release `tiles.image` with `releasePipelineImageBuffer`.

**`options`** (`RenderAudioPeaksImageOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `fromBucket` | `0` | First bucket of the first image. |
| `bucketsPerImage` | required | Buckets one image covers: image `i` starts at `fromBucket + i · bucketsPerImage`. |
| `images` | `1` | Images to draw. |
| `width` / `height` | required | Pixels per image. |
| `gain` | `1` | Scales the amplitude (1: a full-scale sample reaches the lane's edge). |
| `waveColor` | `'#2563eb'` | `#rgb` or `#rrggbb` (no alpha). |
| `backgroundColor` | `'#111827'` | `#rgb` or `#rrggbb` (no alpha). |

### `peaks.destroy()`

```ts
function destroy(): Promise<void>;
```

```ts
await peaks.destroy();
```

Frees the native result. Calling it twice is harmless; other calls afterwards fail with `AUDIO_PEAKS_NOT_FOUND`.

### `getAudioPeaksStats()`

```ts
function getAudioPeaksStats(): Promise<AudioPeaksStats>; // { count, bytes }
```

```ts
const { count, bytes } = await getAudioPeaksStats();
```

How many peak results are held natively and their total size, for a memory readout or a leak check.

---

## Sizing by bucket count

With `buckets` the length is chosen from the source's duration. When the audio runs longer than that estimate (a file whose length is only an estimate), neighbouring buckets are merged and the length doubles, so the memory stays bounded. The result may then have fewer buckets than asked; read `bucketUs` for the length it used. Merging is exact: the buckets equal a direct run at the final length.

## Drawing a timeline

- Draw the waveform tiles with `renderImage` and show them with `OfflineImageBufferFrameView`, next to thumbnails from `renderVideoThumbnails` ([videobuffer-offline.md](videobuffer-offline.md)).
- Scrolling a strip of such tiles keeps the frame rate of a strip with empty tiles. Drawing the same waveform as one Skia path canvas per tile is about 4 % slower (while the project loads: about 2 % slower with `renderImage` tiles, about 6 % with Skia canvases).
- A thumbnail batch takes its decoder from the same budget as a preview: on a device with one software decode slot, a batch that needs software decoding fails at once with `VIDEO_DECODER_BUSY` while a preview decodes in software. Render the strip before the preview opens, or retry while the preview is paused or after `destroy()`.

## Lossy files

Decoders can differ in the priming samples they drop, so peaks of an MP3 or AAC file can differ from another tool's by a fraction of a bucket's worth of samples.

---

## JS Events

`computeAudioPeaks` sends no events; it resolves when the peaks are complete. Stop it with `signal`.

## Error codes

- Import `AudioPeaksErrorCode` as a type from `react-native-sherpa-onnx/audiopeaks` for the corresponding code strings.

| Code | Meaning |
| --- | --- |
| `AUDIO_PEAKS_INVALID_ARGUMENT` | Neither or both of `bucketUs` / `buckets`, a bucket shorter than a frame, a bad range or channel count, a bad colour, or a value above `Number.MAX_SAFE_INTEGER`. |
| `AUDIO_PEAKS_SOURCE_FAILED` | The source cannot be read or decoded (missing file, a video without audio, an empty range). |
| `AUDIO_PEAKS_TOO_LARGE` | More than `maxBuckets` buckets with `bucketUs`. |
| `AUDIO_PEAKS_CANCELLED` | `signal` aborted (`name: 'AbortError'`). |
| `AUDIO_PEAKS_NOT_FOUND` | The result was destroyed. |

## Types and constants

```ts
import { computeAudioPeaks, getAudioPeaksStats } from 'react-native-sherpa-onnx/audiopeaks';

import type {
  AudioPeaksSource, // { file } | { buffer } | { video, track? }
  ComputeAudioPeaksOptions, // bucketUs | buckets, channels, fromUs, toUs, maxBuckets, signal
  AudioPeaks, // the result: shape, readouts, copyInto, read, renderImage, destroy
  CopyAudioPeaksOptions, // fromBucket, bucketCount, mergeBuckets
  RenderAudioPeaksImageOptions, // tiles: fromBucket, bucketsPerImage, images, width, height, gain, waveColor, backgroundColor
  AudioPeaksImages, // { image, width, height, images }
  AudioPeaksStats, // { count, bytes }
} from 'react-native-sherpa-onnx/audiopeaks';
```

## See also

- [Audio mixer](audiomix.md): `measureLevels` for peak / RMS of a mix.
- [Video buffers — offline](videobuffer-offline.md): `renderVideoThumbnails`.
- [Video preview](videopreview.md)
- [Audio visualization](audio-visualization.md): spectrum bars and spectrograms.

## Use case examples

<details>
<summary>Zoom levels for a scrolling waveform</summary>

```ts
const peaks = await computeAudioPeaks({ buffer: recording }, { bucketUs: 10_000 });
const dest = new Float32Array(peaks.floatsPerBucket * 400);
// zoom = 1, 2, 4 … buckets per pixel column
const drawn = peaks.copyInto(dest, { fromBucket: firstVisible * zoom, bucketCount: 400, mergeBuckets: zoom });
```

</details>

<details>
<summary>Waveform tiles next to thumbnails</summary>

```ts
const peaks = await computeAudioPeaks({ video }, { buckets: 7200, channels: 2 });
const tiles = await peaks.renderImage({ bucketsPerImage: 300, images: 24, width: 240, height: 48 });
// <OfflineImageBufferFrameView buffer={tiles.image} frameIndex={i} />
await peaks.destroy(); // the tiles stay valid until releasePipelineImageBuffer(tiles.image)
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
