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
| `release()` | Frees the result. |

### `getAudioPeaksStats()`

`{ count, bytes }`: the peaks held natively.

### Errors

`AUDIO_PEAKS_INVALID_ARGUMENT` (neither or both of `bucketUs` / `buckets`, a bucket shorter than a frame, a bad range or channel count), `AUDIO_PEAKS_SOURCE_FAILED` (unreadable file, a video without audio, an empty range), `AUDIO_PEAKS_TOO_LARGE`, `AUDIO_PEAKS_CANCELLED`, `AUDIO_PEAKS_NOT_FOUND` (released).

## Notes

- Stereo AudioBuffers made by `decodeFileToOfflineBuffer` with `forceMono: false` are labelled `channelCount: 1` today (a known issue of that call), so their peaks read as mono samples of interleaved data. Decode them mono, or use the file as the source.
- Lossy files: the SDK's decoder and the `ffmpeg` command line can differ in the priming samples they drop, so peaks of an MP3 or AAC file differ by a fraction of a bucket's worth of samples between the two.
- Thumbnails for a timeline come from `renderVideoThumbnails` (the compositor, one decode session per batch). On a device with one hardware decoder slot a batch fails with `VIDEO_DECODER_BUSY` while a preview holds the decoder.

## Tests

Host tests (`test/cpp/videobuffer/audio_peaks_test.cpp`, `audio_peaks_ffmpeg_test.cpp`) check the bucket rule against an independent assignment (every frame gets its bucket index from a formula, not by walking boundaries) at bucket lengths that are not whole frames, and files against `scripts/peaks/reference_peaks.py` (`ffmpeg` decodes, plain Python assigns the buckets; goldens in `test/fixtures/videobuffer/expected/peaks_*.txt`). The memory bound is tested with a one-hour feed (the working set does not change with the length) and a half-hour file (the resident set does not grow by the size of the decoded audio).

## See also

- [Audio mixer](audiomix.md) (`measureLevels` for peak / RMS of a mix)
- [Video buffers — offline](videobuffer-offline.md) (`renderVideoThumbnails`)
- [Video preview](videopreview.md)
