# Audio peaks (`react-native-sherpa-onnx/audiopeaks`)

## Introduction

`computeAudioPeaks` reads an audio source once and keeps the lowest and the highest sample per bucket, which is what a timeline draws as a waveform. The decode is streamed: the decoded audio is never kept, so a file that is ten hours long costs what its bucket count costs. The peaks stay in native memory; JavaScript gets a small description and copies slices into its own `Float32Array` when it draws.

## Concepts

- **Bucket**: a run of frames. Bucket `i` holds the frames `[floor(i·bucketUs·rate/10⁶), floor((i+1)·bucketUs·rate/10⁶))`, counted from the first frame of the range. The last bucket may be shorter. A bucket must hold at least one frame (`bucketUs · rate ≥ 10⁶`).
- **Channels**: `1` (default) averages the channels, `2` keeps left and right (a mono source gives the same values twice). Sources with more than two channels are downmixed to two by the decoder first.
- **Layout**: `[min, max]` per output channel, bucket after bucket, as float32 (`channels · 2` floats per bucket, `floatsPerBucket`).
- **Two ways to size it**:
  - `bucketUs`: the bucket length. The result grows with the length of the source and fails with `AUDIO_PEAKS_TOO_LARGE` beyond `maxBuckets` (default 4 194 304).
  - `buckets`: at most this many buckets. The length is chosen from the source's duration; if the audio runs longer than the estimate (a file whose length is only an estimate), neighbouring buckets are merged and the length doubles. The result may have fewer buckets than asked; read `bucketUs` for the length it used. Merging is exact: the buckets equal a direct run at the final length.
- **Sources**: a file (any format the SDK's FFmpeg decodes; read at its own sample rate), an offline AudioBuffer (read in place), the audio track of an offline VideoBuffer. `fromUs` / `toUs` cut a range; bucket 0 starts at `fromUs`.
- **Memory**: the working set is the result (`workingBytes`), not the samples. With `buckets` it is fixed up front. The decoder's own block buffers (a few KiB) come on top.
- **Drawing**: `peaks.renderImage({ bucketsPerImage, images, width, height })` rasterizes the result natively, one RGB image per tile, into one offline image buffer. A timeline shows a tile's waveform with an `OfflineImageBufferFrameView` (`frameIndex` = tile), the same view that shows thumbnails, so scrolling costs one `ImageView` per tile and no JavaScript per frame. Each pixel column takes the min / max of its buckets; stereo draws left above right.
- **Handing data to JS**: no large array crosses the bridge. `computeAudioPeaks` resolves a description; `peaks.copyInto(dest)` is a JSI copy into a caller-owned `Float32Array` (the same way `copyOfflineAudioBufferSamplesInto` works), so a drawing loop can reuse one array. `mergeBuckets` gives a coarser zoom level from the same result without computing again.

```mermaid
flowchart LR
  F[File<br/>FFmpeg decode, streamed] --> A[Accumulator<br/>min / max per bucket]
  V[Video track<br/>packets, streamed] --> A
  B[AudioBuffer<br/>read in place] --> A
  A --> S[(Native result<br/>pk_… handle)]
  S -->|small description| JS[JS]
  S -->|copyInto: JSI copy| Y[Float32Array<br/>reused by the drawing loop]
```

## Quick start

```ts
import { computeAudioPeaks } from 'react-native-sherpa-onnx/audiopeaks';

// 800 buckets for a waveform; the length is chosen from the file.
const peaks = await computeAudioPeaks({ file: musicFile }, { buckets: 800 });
console.log(peaks.bucketCount, peaks.bucketUs, peaks.byteLength, peaks.computeMs);

// One array for the drawing loop; nothing is allocated per frame.
const dest = new Float32Array(peaks.floatsPerBucket * 200);
const n = peaks.copyInto(dest, { fromBucket: 400, bucketCount: 200 });
draw(dest, n);

// A coarser level from the same result: 8 buckets merged into 1.
const overview = peaks.read({ mergeBuckets: 8 });

await peaks.release();
```

## API reference

### `computeAudioPeaks(source, options)`

`source`: `{ file: FileSource }`, `{ buffer }` (offline AudioBuffer) or `{ video, track?: 0 }` (offline VideoBuffer).

| Option | Meaning |
| --- | --- |
| `bucketUs` | Bucket length (µs). Exactly one of `bucketUs` and `buckets`. |
| `buckets` | At most this many buckets (see above). |
| `channels` | `1` (default) or `2`. |
| `fromUs`, `toUs` | Range on the source timeline (default: all). |
| `maxBuckets` | Largest result with `bucketUs` (default 4 194 304). |
| `signal` | `AbortSignal`: stops the native decode (`AUDIO_PEAKS_CANCELLED`). |

Resolves an `AudioPeaks`:

| Field | Meaning |
| --- | --- |
| `peaksId` | Native handle (`pk_…`). |
| `bucketCount`, `bucketUs`, `channels`, `sampleRate`, `floatsPerBucket` | The shape. |
| `durationUs`, `startUs` | Audio covered and the source time of bucket 0. |
| `byteLength` | Size of the result in native memory. |
| `computeMs`, `workingBytes`, `decodedFrames` | Time, the most memory the computation held, frames taken. |
| `copyInto(dest, { fromBucket, bucketCount, mergeBuckets })` | Copies into a `Float32Array`; returns the buckets written. |
| `read(options)` | The same into a new array (small slices). |
| `renderImage({ fromBucket, bucketsPerImage, images, width, height, gain, waveColor, backgroundColor })` | Draws the peaks into an image buffer (frame `i` = image `i`). Release the buffer with `releaseOfflineImageBuffer`. |
| `release()` | Frees the result. |

### `getAudioPeaksStats()`

`{ count, bytes }`: the peaks held natively.

### Errors

`AUDIO_PEAKS_INVALID_ARGUMENT` (neither or both of `bucketUs` / `buckets`, a bucket shorter than a frame, a bad range or channel count), `AUDIO_PEAKS_SOURCE_FAILED` (unreadable file, a video without audio, an empty range), `AUDIO_PEAKS_TOO_LARGE`, `AUDIO_PEAKS_CANCELLED`, `AUDIO_PEAKS_NOT_FOUND` (released).

## Notes

- Stereo AudioBuffers made by `decodeFileToOfflineBuffer` with `forceMono: false` are labelled `channelCount: 1` today (a known issue of that call), so their peaks read as mono samples of interleaved data. Decode them mono, or use the file as the source.
- Lossy files: the SDK's decoder and the `ffmpeg` command line can differ in the priming samples they drop, so peaks of an MP3 or AAC file differ by a fraction of a bucket's worth of samples between the two.
- Thumbnails for a timeline come from `renderVideoThumbnails` (the compositor, one decode session per batch). On a device with one hardware decoder slot a batch fails with `VIDEO_DECODER_BUSY` while a preview holds the decoder.

## A timeline on a low-end phone (S3)

The Composition screen's timeline strip puts thumbnails (`renderVideoThumbnails`, 120 thumbnails of 120 px in batches of 24) and the waveform of a 10 minute project (stereo AAC video, 640×360) in a horizontally scrolling strip that reuses a few tiles. `scripts/compose/run_timeline_bench.sh` scrolls it at a constant speed (a JavaScript-driven `scrollTo` every frame, the hard case) through the load and for 12 s afterwards, and reads the display's own frame statistics (`dumpsys gfxinfo`) and the process memory for exactly those spans; `timeline_summary.py` prints them. Percentages are frames over the deadline.

Galaxy A03 (SM-A035F, Unisoc, Mali-G57, 720×1600, release build), steady phase, everything loaded:

| Tiles draw | Frames per second | Janky frames | 99th percentile |
| --- | --- | --- | --- |
| nothing (the floor of the scrolling itself) | 59.1 | 0.6 % | 24 ms |
| thumbnails | 60.3 | 0.0 % | 19 ms |
| waveform as Skia paths, one canvas per tile | 56.6 | 13.4 % | 69 ms |
| thumbnails + Skia waveform | 56.6 | 21.4 % | 65 ms |
| waveform from `renderImage` | 60.2 | 0.15 % | 23 ms |
| thumbnails + `renderImage` waveform | 59.2 | 0.9 % | 23 ms |
| the same at 2.5× the scroll speed (1500 dp/s) | 59.1 | 1.5 % | 22 ms |

- The Skia canvases cost more than the whole rest of the strip; drawing the waveform natively into the same kind of image buffer as the thumbnails brings it back to the floor. That is why `peaks.renderImage` exists.
- While the project loads (peaks and all 120 thumbnails at once, 11.0 to 11.4 s) the strip scrolls at 58.4 fps with 3.3 % janky frames (native waveform), 55.6 fps with 24 % (Skia). One earlier run with thumbnails only showed every frame over the deadline while the batches rendered (median 31 ms); it did not repeat, the likely cause is the compositor's thumbnail renders sharing the Mali GPU with the UI.
- Time: the peaks of the 10 minutes (26.5 million frames decoded) take 1.4 s while the thumbnails render, a 57.6 KB result (7200 buckets of 83 ms, mono; the computation held 57.8 KB). 24 thumbnails take 2.2 to 2.4 s (a batch is one decode session; ≈ 95 ms each), all 120 11.0 to 11.4 s, the first batch after 2.4 to 2.7 s. The 60 waveform tiles (480×96) take 20 to 23 ms.
- Memory (`dumpsys meminfo` PSS): 170 to 174 MB before, 196 to 218 MB when loaded, 184 to 205 MB while scrolling; the thumbnails (120 × 120×66 RGB) and the waveform tiles (60 × 480×96 RGB) are 11 MB of that.
- iOS simulator (Mac GPU, not comparable for speed): peaks in 0.43 s, 120 thumbnails in 4.3 s, the JavaScript thread at 60.0 fps with no frame over 20 ms.
- Not measured: a preview holding the only hardware decoder while the thumbnails render (they fail with `VIDEO_DECODER_BUSY`, see above), and the Nothing phone.

Run it (device attached, release APK installed or passed in):

```sh
zsh scripts/compose/run_timeline_bench.sh <adb serial> <app-release.apk | skip-install> <outdir> <project.mp4> [request.json]
python3 scripts/compose/timeline_summary.py <outdir>
```

The request (`{ "clip": "project.mp4", "scrollDpPerSec": 600, "steadyMs": 12000, "draw": "both" | "thumbs" | "peaks" | "none", "waveRenderer": "image" | "skia" }`) is optional.

## Tests

Host tests (`test/cpp/videobuffer/audio_peaks_test.cpp`, `audio_peaks_ffmpeg_test.cpp`) check the bucket rule against an independent assignment (every frame gets its bucket index from a formula, not by walking boundaries) at bucket lengths that are not whole frames, and files against `scripts/peaks/reference_peaks.py` (`ffmpeg` decodes, plain Python assigns the buckets; goldens in `test/fixtures/videobuffer/expected/peaks_*.txt`). The memory bound is tested with a one-hour feed (the working set does not change with the length) and a half-hour file (the resident set does not grow by the size of the decoded audio).

## See also

- [Audio mixer](audiomix.md) (`measureLevels` for peak / RMS of a mix)
- [Video buffers — offline](videobuffer-offline.md) (`renderVideoThumbnails`)
- [Video preview](videopreview.md)
