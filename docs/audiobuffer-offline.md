# Pipeline audio buffers — offline (`audiobuffer`)

## Introduction

**Immutable offline clips** (full PCM on the native side): file-backed or in-memory. Used as input/output for **batch** STT, TTS, alignment, and enhancement.

**Import path:** `react-native-sherpa-onnx/audiobuffer`

For decode/save helpers, see `react-native-sherpa-onnx/audio` and [audio-conversion.md](audio-conversion.md). For live/ring-buffer workflows, see [Pipeline audio buffers — live / streaming](audiobuffer-streaming.md).

Practical default policy: buffers are `16000` Hz unless you explicitly choose a different rate (`targetSampleRateHz: 0` to keep source/native rate, or `targetSampleRateHz > 0` for an explicit target).

---

## Concepts

| Kind | What it is | Typical use |
| --- | --- | --- |
| **[Offline buffer](audiobuffer-offline.md)** | One-shot, **immutable** clip: full PCM decoded on the native side (small clips in memory, large WAVs often **file-backed**). | Batch STT/TTS/alignment, preparing a file once, then feeding it into APIs via a **buffer ref/id** (prefer refs) instead of a huge float array in JS. |
| **[Live buffer](audiobuffer-streaming.md)** | **Rolling** window (ring) plus optional **spool** for long sessions; lifecycle **`recording` → `finished`**. Mic, file replay, and native pipeline workers all **append** on the native side. | Mic capture, streaming STT/enhancement, waveform UI, any stage that must grow over time while another native consumer **drains** the same buffer. |

**Offline and live work together:** both are referenced by **stable buffer ids** and the same TurboModule surface. From JS you can build **offline → live** (`appendOfflineToLiveAudioBuffer`, documented on the [live / streaming](audiobuffer-streaming.md) page) and **live → offline** with **`createOfflineAudioBufferFromLive`** below.

**Why this is fast:** apps orchestrate with **ids and small control calls**; bulk audio is not shuttled through the JS bridge sample-by-sample. Native code owns decode, resampling, and backing storage; live buffers add a native ring and optional spool I/O.

When this buffer is used in a playback or mic+playback pipeline, choose input/output devices through `react-native-sherpa-onnx/audio` with `setPipelineAudioRoutePreference(...)` (and `listAvailableInputDevices()` / `listAvailableOutputDevices()`).

---

## Main API (summary)

Offline inference readers, including STT and alignment, require mono PCM. An interleaved input fails with `AUDIO_INVALID_ARGUMENT`. Decode with `forceMono: true` to downmix.

### General

- `getPipelineAudioBufferInfo`, `releasePipelineAudioBuffer`

### Offline buffer

- `createEmptyOfflineAudioBuffer`, `createOfflineAudioBufferFromFile`, `createOfflineAudioBufferFromSamples`, `createOfflineAudioBufferFromLive`, `transferOfflineAudioBufferFromLive`, `createOfflineAudioBufferFromOffline`
- `createOfflineAudioBufferFromRanges` (copy time ranges into a new buffer, with a time mapping)
- `createOfflineAudioBufferFromDifference` (`mix − part`, sample by sample, into a new buffer)
- `getOfflineAudioBufferSamplesSlice`, `copyOfflineAudioBufferSamplesInto`
- `installJsi`, `isJsiAvailable`

Types: see [`src/audiobuffer/types.ts`](../src/audiobuffer/types.ts). Offline create helpers return **`OfflineAudioBufferRef`** (`info` + `OfflineBufferHandle`). Buffer parameters use **`OfflineAudioBufferIdSource`** or **`PipelineAudioBufferIdSource`**: pass the ref, last **`PipelineAudioBufferInfo`**, a branded handle, or a raw string id.

---

## Quick start

```ts
import {
  createOfflineAudioBufferFromFile,
  createEmptyOfflineAudioBuffer,
  createOfflineAudioBufferFromSamples,
  getPipelineAudioBufferInfo,
  getOfflineAudioBufferSamplesSlice,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

// 1) Decode once on native side (optional resample/downmix during decode).
const fromFile = await createOfflineAudioBufferFromFile(
  { kind: 'fs', path: '/tmp/input.wav' },
  { targetSampleRateHz: 16000, forceMono: true }
);

// 2) Prepare an empty output buffer for batch producers (for example TTS output).
const output = await createEmptyOfflineAudioBuffer(16000);

// 3) Read a small slice for UI/debug without copying full PCM into JS.
const head = getOfflineAudioBufferSamplesSlice(fromFile, 0, 320);
console.log(head.length);

// 4) Inspect metadata and release when done.
const info = await getPipelineAudioBufferInfo(fromFile);
console.log(info.kind, info.sampleRate, info.durationUs);

const fromSamples = createOfflineAudioBufferFromSamples(new Float32Array([0.1, 0.2, 0.3]), 16000);
await releasePipelineAudioBuffer(fromFile);
await releasePipelineAudioBuffer(fromSamples);
await releasePipelineAudioBuffer(output);
```

The common pattern is: create/decode once, pass refs/ids to batch feature APIs, then release buffers explicitly.

---

## API reference

All signatures below are exported from `react-native-sherpa-onnx/audiobuffer`. Unless noted, buffer arguments accept the matching `*IdSource` union (ref, info snapshot, handle, or string).

Ref-first usage is recommended: pass the buffer ref directly. Raw string ids are optional; malformed ids are rejected early with `AUDIO_INVALID_ARGUMENT`.

### General

#### `getPipelineAudioBufferInfo(buffer)`

```ts
function getPipelineAudioBufferInfo(
  buffer: PipelineAudioBufferIdSource
): Promise<PipelineAudioBufferInfo>;
```

```ts
const info = await getPipelineAudioBufferInfo(offline);
console.log(info.kind, info.state);
```

Works for **live** buffers too (`kind: 'livePcmBuffer'`). For live buffers, `ref.info` from `createEmptyLiveAudioBuffer` is only a creation snapshot — see [`info` lifecycle](audiobuffer-streaming.md#info-lifecycle-live-buffers) and use `finalizeLiveAudioBuffer` / `refreshLiveAudioBufferInfo`.

`OfflineAudioBufferInfo` includes an optional `storageKind?: 'ram' | 'mmap'`.
- Default: `'ram'` (when `storageKind` is omitted / `undefined`)
- `storageKind: 'mmap'` indicates a file-backed / memory-mapped backing strategy.
- A decoded buffer becomes `'mmap'` above a device threshold: 8 MiB of PCM with 3–6 GB RAM, ×0.75 below that, ×1.5 up to 12 GB, ×2 above, kept within 4–32 MiB. iOS and Android use the same rule.

#### `releasePipelineAudioBuffer(buffer)`

```ts
function releasePipelineAudioBuffer(buffer: PipelineAudioBufferIdSource): Promise<void>;
```

```ts
await releasePipelineAudioBuffer(offline);
```

### Offline buffer

#### `createOfflineAudioBufferFromFile(source, options?)`

```ts
function createOfflineAudioBufferFromFile(
  source: FileSource,
  options?: AudioDecodeOptions
): Promise<OfflineAudioBufferRef>;
```

```ts
const offline = await createOfflineAudioBufferFromFile(
  { kind: 'fs', path: '/tmp/input.wav' },
  { targetSampleRateHz: 16000, forceMono: true }
);
console.log(offline.info.sampleRate, offline.info.bufferId);

// From a content URI (Android):
const fromUri = await createOfflineAudioBufferFromFile({ kind: 'contentUri', uri: pickedUri });

// With progress + cancellation:
const controller = new AbortController();
const decoded = await createOfflineAudioBufferFromFile(
  { kind: 'fs', path: '/tmp/input.flac' },
  {
    targetSampleRateHz: 16000,
    onProgress: (event) => console.log(event.percent),
    signal: controller.signal,
  }
);
```

The decode path uses FFmpeg plus a WAV fast path internally. `source` is a `FileSource` (see [fileio.md](fileio.md)).

| Kind | How the file is opened |
| --- | --- |
| `fs` / `app` (`cache`, `files`, …) / `pad` / iOS `appBundle` / iOS `securityScoped` | Direct path. |
| Android `app` + `apkAsset` | APK zip entry has no fd. Copied to `<cache>/fileio_apkasset/…` on first open; later opens are a cache hit. |
| Android `contentUri` with ParcelFileDescriptor | Opened via `/proc/self/fd/N` (seekable). |
| Android `contentUri` stream (no PFD) | Copied to a decode temp and deleted after decode (not `fileio_nofd`). |

Audio buffer and segment frame counts convert to whole microseconds by flooring
`frames × 1,000,000 / sampleRate`. For example, one frame at 16 kHz is 62 µs.
When used as range boundaries, those timestamps convert back using
`ceil(us × sampleRate / 1,000,000 - 1e-9)` and are clamped to the available frames.

When you only need **duration** and not PCM, use [`probeAudioFileDuration`](./audio-conversion.md#probeaudiofiledurationsource) from `react-native-sherpa-onnx/audio` instead of creating an offline buffer. To read **container format and codec** from file content before decode, use [`probeAudioFileContainer`](./audio-conversion.md#probeaudiofilecontainersource).

Options:

- `targetSampleRateHz`: decode target rate semantics:
  - omit / `undefined` → `16000` Hz
  - `0` → keep source rate
  - `> 0` → resample to that exact rate
- `forceMono`: downmix during decode; default `true`. With `false` the source channels are kept: `info.channelCount` is the source count and the buffer holds interleaved samples (L, R, L, R, ...). `info.numSamples` counts all interleaved samples (frames × `channelCount`); `info.durationUs` is `numSamples / channelCount / sampleRate` in µs (computed natively from the frames). Offline resample, range merge, speech segmentation (`segmentOfflineBuffer`, and so the offline audio pipelines and offline VAD built on it) accept mono buffers only: a multi-channel buffer rejects with `AUDIO_INVALID_ARGUMENT` (there is no downmix of a finished buffer, decode with the default `forceMono: true`). `getOfflineAudioBufferSamplesSlice` counts frames, not interleaved samples
- `onProgress`: receives `DecodeProgressEvent`
- `signal`: aborts decode and rejects with `DECODE_CANCELLED`.

Cancel registry: a cancel (this one, `cancelAudioSave`, the file, image, TTS, OCR, peaks, speaker-embedding and archive cancels) ends in one native cancel registry on both platforms: it takes effect at once and no thread polls for it. A decode, save, ingest, video extract, file copy, image create, TTS synthesis and archive extract registers its id on the calling thread before its work is queued, so a cancel that arrives while the work waits applies when it starts; a cancel that came before the call belongs to an older run of the id and is dropped. Audio peaks, speaker embedding and (on Android) OCR register when their worker starts and keep a cancel that arrived first (at most 64 ids, 60 s).

#### `createOfflineAudioBufferFromSamples(samples, inputSampleRateHz, channelCountOrOptions?, options?)`

```ts
function createOfflineAudioBufferFromSamples(
  samples: Float32Array,
  inputSampleRateHz: number,
  channelCountOrOptions?: number | { targetSampleRateHz?: number },
  options?: { targetSampleRateHz?: number }
): OfflineAudioBufferRef;
```

```ts
const offline = createOfflineAudioBufferFromSamples(
  new Float32Array([0.1, 0.2, 0.3]),
  16000,
  1,
  { targetSampleRateHz: 0 }
);
```

This path is synchronous and uses JSI (`ArrayBuffer`/`Float32Array`) for bulk sample transport.

`targetSampleRateHz` semantics for samples import:

- omit / `undefined` → `16000` Hz
- `0` → keep `inputSampleRateHz`
- `> 0` → resample to that exact rate before writing to the offline buffer

#### `createEmptyOfflineAudioBuffer(sampleRate, channelCount?)`

```ts
function createEmptyOfflineAudioBuffer(
  sampleRate: number,
  channelCount?: 1
): Promise<OfflineAudioBufferRef>;
```

```ts
const emptyOut = await createEmptyOfflineAudioBuffer(22050);
console.log(emptyOut.info.numSamples); // 0
```

Creates an empty offline buffer that can be populated by native pipeline producers (for example TTS/Enhancement output).
The buffer starts unpopulated (`numSamples = 0`) and remains immutable once native writing completes.

#### `getOfflineAudioBufferSamplesSlice(offlineBuffer, startFrame, frameCount)`

```ts
function getOfflineAudioBufferSamplesSlice(
  offlineBuffer: OfflineAudioBufferIdSource,
  startFrame: number,
  frameCount: number
): Float32Array;
```

```ts
const head = getOfflineAudioBufferSamplesSlice(offline, 0, 320);
```

`startFrame` and `frameCount` count **frames**: a frame has one sample per channel (interleaved), so the result holds `frameCount * channelCount` floats. It is shorter near the end of the buffer and empty past it. For a mono buffer, frames and samples are the same numbers.

Supports both in-memory offline buffers (`info.storageKind === 'ram'`) and file-backed offline buffers (`info.storageKind === 'mmap'`).

Each call returns a **new** array backed by native memory; it is freed when the JS garbage collector collects the array. The size is reported to the JS engine, so dropped slices are collected in time, but code that reads many windows in a loop should reuse one array with `copyOfflineAudioBufferSamplesInto`.

#### `copyOfflineAudioBufferSamplesInto(offlineBuffer, startFrame, dest)`

```ts
function copyOfflineAudioBufferSamplesInto(
  offlineBuffer: OfflineAudioBufferIdSource,
  startFrame: number,
  dest: Float32Array
): number; // frames copied
```

```ts
const n = copyOfflineAudioBufferSamplesInto(offline, 0, window);
```

Reads samples into an array you own, for loops over many windows (waveforms, meters, custom DSP) without a new array per read. It copies whole frames from `startFrame` into `dest` (from index 0) and returns how many frames were copied. A frame is `channelCount` interleaved floats, so `dest` takes up to `dest.length / channelCount` frames (a mono buffer: `dest.length`); fewer near the end of the buffer, and the rest of `dest` keeps its old values. Pass `dest.subarray(a, b)` to fill part of a larger array. A non-`Float32Array` `dest` or a negative / non-integer `startFrame` → `AUDIO_INVALID_ARGUMENT`.

Reusing one array for every window:

```ts
const window = new Float32Array(48_000); // one array for every window
for (let start = 0; start < info.numSamples; start += window.length) {
  const n = copyOfflineAudioBufferSamplesInto(offline, start, window);
  render(window.subarray(0, n));
}
```

#### Convert offline buffer to file

Use the audio save module for all output formats, including WAV:

```ts
import { saveAudioAsFile, saveAudioAsWav16k } from 'react-native-sherpa-onnx/audio';

await saveAudioAsFile(offline, { kind: 'fs', path: '/tmp/offline.wav' }, 'wav');
await saveAudioAsWav16k(offline, { kind: 'fs', path: '/tmp/offline_16k.wav' });
await saveAudioAsFile(offline, { kind: 'fs', path: '/tmp/offline.flac' }, 'flac');

// Multi-range export (native concat; no JS Float32 merge). Times in µs, `toUs` is exclusive.
await saveAudioAsFile(offline, { kind: 'fs', path: '/tmp/selection.wav' }, 'wav', {
  ranges: [
    { fromUs: 0, toUs: 1_500_000 },
    { fromUs: 4_000_000, toUs: 5_200_000 },
  ],
});

// Same API with a FileSource — decode stays native.
await saveAudioAsFile(
  { kind: 'fs', path: '/tmp/archive.opus' },
  { kind: 'fs', path: '/tmp/selection.m4a' },
  'm4a',
  { ranges: [{ fromUs: 12_000_000, toUs: 18_000_000 }] }
);
```

Omitted / empty `ranges` keeps full-input behavior. Overlapping or touching ranges are merged before encode. Invalid bounds throw `AUDIO_SAVE_INVALID_RANGE`; a selection that yields zero frames throws `AUDIO_SAVE_BUFFER_EMPTY`.

### Conversion: Offline buffer <--> Live buffer

#### `createOfflineAudioBufferFromLive(liveBuffer, options?)`

```ts
function createOfflineAudioBufferFromLive(
  liveBuffer: LiveAudioBufferIdSource,
  options?: OfflineFromLiveOptions
): Promise<OfflineAudioBufferRef>;
```

```ts
const offlineFromLive = await createOfflineAudioBufferFromLive(live, {
  mode: 'fullIfSpooled',
});

// or, instead: resample to a model rate while moving (one call per live buffer)
const offline48k = await createOfflineAudioBufferFromLive(live, {
  mode: 'fullIfSpooled',
  targetSampleRateHz: 48000,
});
```

Both calls move the recording, so a live buffer takes only one of them. To get several results from one recording, use the convert-once-then-copy recipe below.

`targetSampleRateHz` semantics (same idea as file/fromSamples keep-source default):

| Value | Behavior |
| --- | --- |
| omitted / `undefined` | Keep the live buffer's sample rate (fast path: spool/snapshot) |
| `0` | Keep the live buffer's sample rate |
| `> 0` | Force that rate when different (band-limited native resample, see [Resampling](#resampling)) |

When the target rate differs from the live rate, the recording is resampled (mono only) straight from the spool or the ring into the new buffer. Matching rates adopt a large spool without copying it. A recording with fewer frames than one at the new rate gives an empty buffer.

**Move or copy:**

| `mode` | Effect on the live buffer |
| --- | --- |
| `'fullIfSpooled'` (default) | The recording is **moved** into the offline buffer. It needs a **finalized** live buffer with **no open cursors**; otherwise the call rejects (`AUDIO_TRANSFER_INVALID_STATE`, `AUDIO_TRANSFER_CURSORS_ACTIVE`) and the live buffer stays valid. After a successful move the live handle is invalid: any later use rejects with `AUDIO_BUFFER_INVALIDATED`, and releasing it is harmless. A spool you set with `retention: { mode: 'path', path }` or `{ mode: 'maxDuration', maxMs, path }` is never deleted. A live buffer created with `retention: 'none'` has no spool: its ring is copied. |
| `'windowSnapshot'` | Only the current ring window is **copied**. The live buffer stays valid. |

Resampling follows the mode: the result is a resampled copy, and the live handle is invalidated only if the mode moves it.

To run several operations on one recording, convert once and copy from the offline buffer:

```ts
const base = await createOfflineAudioBufferFromLive(live); // moves; `live` is invalid now
const run1 = await createOfflineAudioBufferFromOffline(base);
const run2 = await createOfflineAudioBufferFromOffline(base, { targetSampleRateHz: 16000 });
```

A negative or non-finite `targetSampleRateHz` rejects with `AUDIO_INVALID_ARGUMENT`. `windowSnapshot` of a live buffer that holds no samples gives an empty offline buffer.

**Your spool file stays yours, and the buffer reads it in place.** A large recording that kept the same sample rate is not copied: the offline buffer maps the file you set with `retention: { mode: 'path', path }`. While that buffer lives:

- Do not truncate or overwrite the file in place (no `ftruncate`, no opening it for writing without replacing it). Deleting it, moving it, renaming it or replacing it with a new file is fine: the buffer keeps reading the old file.
- Recording to the same path again with `createEmptyLiveAudioBuffer`, and saving or encoding to that path through the SDK (`saveAudioAsFile`, file destinations), are safe: the SDK replaces the file with a new one and the buffer keeps the old one.
- A change made in place from outside is caught on a best-effort basis (the size, or the modification time at one-second granularity): the next read, playback or save of the buffer rejects with `AUDIO_BUFFER_SOURCE_MODIFIED` on both platforms. A rewrite that keeps the size and happens in the same second as the buffer's creation is not seen.
- A save or encode that fails its checks (unknown buffer, live buffer not finalized, empty buffer, modified source) leaves a file already at the destination as it is; the SDK replaces a destination only once the write starts. If a file the buffer maps cannot be replaced at that moment, the write is refused instead of truncating the mapped file: with `FILEIO_WRITE_FAILED` for the file copy, `saveText` / `saveBytes` and the video and image exports (the message starts with `AUDIO_FILE_WRITE_FAILED`), with `AUDIO_SAVE_FILE_WRITE_FAILED` for audio saves on both platforms. A save or export that fails or is cancelled after the write started deletes the destination when the failed write created it, replaced it or truncated and rewrote it in place (the partial file is removed). A file that was already there and is unchanged is kept: a refused write, a failed check and an early failure leave it as it was. On Android the change is detected by size and modification time at one-second granularity.
- Only the SDK's own writes are guarded. A `content://` destination (Android SAF) and any other app, library or user that writes to the file are not protected; keep the spool path to yourself.
- Keep the file in the app's own storage with default file protection. On iOS a file with complete data protection becomes unreadable while the device is locked, and removable storage can disappear; reading a mapped file that the system took away fails.

#### `transferOfflineAudioBufferFromLive(liveBuffer, mode?)`

```ts
function transferOfflineAudioBufferFromLive(
  liveBuffer: LiveAudioBufferIdSource,
  mode?: 'fullIfSpooled'
): Promise<OfflineAudioBufferRef>;
```

```ts
const finished = await finalizeLiveAudioBuffer(live);
const offline = await transferOfflineAudioBufferFromLive(finished); // `live` is invalid now
```

Hands a finalized recording over to a new offline buffer at the live sample rate. It is the same move as `createOfflineAudioBufferFromLive` with `mode: 'fullIfSpooled'` and no `targetSampleRateHz`: the live buffer needs to be finalized with no open cursors, a spool is read in place (a large one becomes the offline buffer's file), a spool you set with `retention: { mode: 'path', path }` is kept, and a failed call leaves the live buffer valid. Only a live buffer created with `retention: 'none'` has no spool; its ring is copied. To change the rate, use `createOfflineAudioBufferFromLive` with `targetSampleRateHz`.

### Conversion: Offline buffer <--> Offline buffer

#### `createOfflineAudioBufferFromOffline(offlineBuffer, options?)`

```ts
function createOfflineAudioBufferFromOffline(
  offlineBuffer: OfflineAudioBufferIdSource,
  options?: OfflineFromOfflineOptions
): Promise<OfflineAudioBufferRef>;
```

```ts
const forEnhancement = await createOfflineAudioBufferFromOffline(offline16k, { targetSampleRateHz: 48000 });
```

Creates a **new** offline buffer; the source stays valid and independent (no adopt/transfer). Use this to copy at the same rate or resample for a downstream model (e.g. 16 kHz STT snapshot → 48 kHz enhancement input).

`targetSampleRateHz` semantics match from-live / fromSamples keep-source default:

| Value | Behavior |
| --- | --- |
| omitted / `undefined` | Keep the source offline buffer's sample rate (PCM copy) |
| `0` | Keep the source sample rate |
| `> 0` | Force that rate when different (band-limited, mono only; see [Resampling](#resampling)) |

`fromUs` / `toUs` (µs; either alone: from the start / to the end) copy only that part of the source (clamped to its length; outside it → `AUDIO_INVALID_ARGUMENT`). The source is read in place, without a full copy. A multi-channel source keeps its channels (whole frames are copied); a range of it at a new rate is refused (`AUDIO_INVALID_ARGUMENT`, mono only).

```ts
// Same-rate copy (new buffer id; source unchanged)
const copy = await createOfflineAudioBufferFromOffline(offline16k);

// Resample for a 48 kHz enhancement engine
const forEnhancement = await createOfflineAudioBufferFromOffline(offline16k, {
  targetSampleRateHz: 48000,
});

// 16 kHz copy of 1:20–1:35 of a 48 kHz clip, for STT on that range
const range16k = await createOfflineAudioBufferFromOffline(clip48k, {
  targetSampleRateHz: 16000,
  fromUs: 80_000_000,
  toUs: 95_000_000,
});
```

#### Resampling

`createOfflineAudioBufferFromOffline`, `createOfflineAudioBufferFromLive`, `createOfflineAudioBufferFromSamples` and `createOfflineAudioBufferFromRanges` convert rates natively with a band-limited (windowed-sinc) resampler: sound above the new Nyquist frequency is filtered out instead of folding back as aliasing, the output has exactly `round(frames × newRate / oldRate)` frames, and frame 0 of input and output is the same instant. With FFmpeg compiled out the same calls fall back to linear interpolation (no anti-alias filter).

CTC alignment, offline diarization and Pyannote speech segmentation use the same native
resampler when the input rate differs from the model rate. For example, 10 frames at
44.1 kHz become 4 frames at 16 kHz. Very short inputs can round to zero frames.

#### `createOfflineAudioBufferFromRanges(offlineBuffer, ranges, options?)`

```ts
function createOfflineAudioBufferFromRanges(
  offlineBuffer: OfflineAudioBufferIdSource,
  ranges: ReadonlyArray<AudioTimeRange>, // { fromUs, toUs } in µs, toUs exclusive
  options?: OfflineFromRangesOptions
): Promise<OfflineAudioBufferFromRangesRef>; // OfflineAudioBufferRef & { mapping }
```

```ts
const speech = await createOfflineAudioBufferFromRanges(recording, [{ fromUs: 0, toUs: 4_000_000 }]);
```

Copies only some time ranges of an offline buffer into a **new** offline buffer, for example only the speech parts, or only the parts in one language, so they can be handed to another engine. The source stays valid.

The ranges are normalised first:

1. Each range is clamped to the source length; ranges that are empty afterwards (`toUs <= fromUs`, or fully outside the source) are dropped.
2. The rest are sorted by start and merged where they overlap or touch (touching ranges get no gap between them).
3. If nothing is left, the call rejects with `AUDIO_INVALID_ARGUMENT` before anything is created.

The merged ranges are copied in source order:

```mermaid
flowchart LR
  S["source: A · · B · · C"] --> N["normalise: clamp, drop empty, sort, merge"]
  N --> R["result: A | gap | B | gap | C"]
  R --> M["mapping: one entry per merged range"]
```

| Option | Default | Meaning |
| --- | --- | --- |
| `gapUs` | `0` | Silence inserted between two merged ranges, in µs |
| `targetSampleRateHz` | keep source | `0` keeps the source rate; `> 0` resamples the result (one more native pass over the result, see `createOfflineAudioBufferFromOffline`) |
| `signal` | — | Stops the copy between two chunks; rejects with `ORCHESTRATION_CANCELLED` (`name: 'AbortError'`) |
| `onProgress` | — | `fraction` (`0`–`1`) after each copied chunk, `1` at the end |

`mapping` has one entry per merged range, in output order: `{ sourceStartUs, sourceEndUs, outputStartUs, outputEndUs }`. The values come from the clamped sample positions (whole µs, floor), so `outputEndUs - outputStartUs` is the copied length; they stay valid after a resample because they are times, not samples.

Memory: the copy is written to a file in the app's temp directory as it goes, so memory use does not grow with the range lengths (a resample with `targetSampleRateHz` holds the resampled result in memory once).

Only **mono** sources are supported (`channelCount` other than `1` rejects with `AUDIO_INVALID_ARGUMENT`); decode with `forceMono: true` (the default of `createOfflineAudioBufferFromFile`).

On error or abort nothing is left behind (the temp file is deleted). Release the result with `releasePipelineAudioBuffer` when done.

```ts
import {
  createOfflineAudioBufferFromRanges,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

// e.g. the parts of a recording where one language is spoken
const parts = [
  { fromUs: 12_000_000, toUs: 47_500_000 },
  { fromUs: 95_200_000, toUs: 130_000_000 },
];

const controller = new AbortController();
const selected = await createOfflineAudioBufferFromRanges(recording, parts, {
  gapUs: 300_000,
  targetSampleRateHz: 16000,
  signal: controller.signal,
  onProgress: (fraction) => console.log(Math.round(fraction * 100), '%'),
});

// ... run another engine on `selected`, get times in the result ...

// Translate a time in the result back to the source
function toSourceUs(outputUs: number): number | undefined {
  const m = selected.mapping.find(
    (e) => outputUs >= e.outputStartUs && outputUs < e.outputEndUs
  );
  return m ? m.sourceStartUs + (outputUs - m.outputStartUs) : undefined; // undefined: inside a gap
}

await releasePipelineAudioBuffer(selected);
```

#### `createOfflineAudioBufferFromDifference(mix, part, options?)`

```ts
function createOfflineAudioBufferFromDifference(
  mix: OfflineAudioBufferIdSource,
  part: OfflineAudioBufferIdSource,
  options?: OfflineFromDifferenceOptions // { gain?: number }
): Promise<OfflineAudioBufferRef>;
```

```ts
const rest = await createOfflineAudioBufferFromDifference(mix, voice);
```

Creates a **new** offline buffer that holds `mix − gain × part`, sample by sample. Both sources stay valid. A typical use: everything except an isolated voice is the original mix minus the extracted voice.

- Both sources must have the same sample rate (`AUDIO_SAMPLE_RATE_MISMATCH` otherwise) and the same channel count (`AUDIO_CHANNEL_COUNT_MISMATCH` otherwise). Resample one of them first with `createOfflineAudioBufferFromOffline` when the rates differ.
- The shorter source counts as silence past its end, so the result has the length of the longer one.
- `gain` (default `1`) scales `part` before it is subtracted; it must be a finite number (`AUDIO_INVALID_ARGUMENT` otherwise).
- Values are not clamped; they can leave `[-1, 1]` when `part` is not a component of `mix`.

The result is held in memory once before it is stored like any other offline buffer.

```ts
import {
  createOfflineAudioBufferFromDifference,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

// `mix`: the original recording; `voice`: the voice a separation engine extracted from it
const rest = await createOfflineAudioBufferFromDifference(mix, voice);

// ... play or save `rest` ...

await releasePipelineAudioBuffer(rest);
```

## Formats

`createOfflineAudioBufferFromFile` sniffs by container, not extension. Output is **float32 PCM**. Default `targetSampleRateHz = 16000`, `forceMono = true`. `0` keeps the source rate. Encode/save is [audio-conversion.md](audio-conversion.md#formats).

| Path | When | Encodings |
| --- | --- | --- |
| WAV fast path (no FFmpeg) | RIFF/WAVE, **mono**, PCM **s16le** or IEEE **f32le**, and target rate is 0 or equals source | Direct float32 |
| FFmpeg | everything else | See table below |
| No FFmpeg + not fast-path | stereo / 24-bit / MP3 / resample needed | `DECODE_INTERNAL_ERROR` |

| FFmpeg demuxers | FFmpeg decoders |
| --- | --- |
| `wav`, `mp3`, `ogg`, `flac`, `mov` (m4a/mp4/mov/3gp), `matroska` (mkv/webm/mka), `aac` (ADTS) | `aac`, `mp3`, `vorbis`, `flac`, `opus`, `pcm_s16le`, `pcm_f32le`, `pcm_s32le`, `pcm_u8` |

The encoder priming the file declares (an MP4 edit list or iTunSMPB tag, the Opus pre-skip, the MP3 encoder delay) is dropped: PCM sample 0 is the first real sample. The encoder padding inside an MP4's last AAC packet (less than one frame) is still delivered.

Android stream-only `contentUri` is copied to a decode temp and deleted after decode (not `fileio_nofd`).

Out of scope: video pixels (use [`videobuffer`](videobuffer-offline.md)), AC-3 / E-AC-3 / DTS, WMA, AMR, AVI / MPEG-TS as audio containers.

## JS Events

Create-time callbacks on `createOfflineAudioBufferFromFile` (below) and `createOfflineAudioBufferFromRanges` ([above](#createofflineaudiobufferfromrangesofflinebuffer-ranges-options)); not on `FromSamples` / empty / from-live / from-offline.

| Callback / control | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `DecodeProgressEvent` | during file decode | `percent`, frame estimates, source rate/channels |
| `signal` | `AbortSignal` | caller aborts | rejects with `DECODE_CANCELLED` |

```ts
const controller = new AbortController();
const offline = await createOfflineAudioBufferFromFile(
  { kind: 'fs', path: '/tmp/input.flac' },
  {
    targetSampleRateHz: 16000,
    onProgress: (e) => console.log(e.percent, e.framesDecoded),
    signal: controller.signal,
  }
);
// controller.abort();
```

## Types and constants

```ts
import type {
  OfflineAudioBufferRef, // created offline buffer ref { info, bufferId }
  OfflineAudioBufferInfo, // metadata for immutable offline PCM buffer
  OfflineAudioBufferIdSource, // ref/handle/id accepted by offline APIs
  PipelineAudioBufferInfo, // discriminated union for offline/live info
  PipelineAudioBufferIdSource, // ref/info/handle/id accepted by shared APIs
  OfflineFromLiveMode, // 'fullIfSpooled' | 'windowSnapshot'
  OfflineFromLiveOptions, // mode + optional targetSampleRateHz
  OfflineFromOfflineOptions, // optional targetSampleRateHz
  OfflineFromDifferenceOptions, // optional gain for createOfflineAudioBufferFromDifference
  AudioTimeRange, // { fromUs, toUs } for createOfflineAudioBufferFromRanges and saveAudioAsFile
  OfflineFromRangesOptions, // gapUs, targetSampleRateHz, signal, onProgress
  OfflineAudioBufferFromRangesRef, // OfflineAudioBufferRef + mapping
  AudioRangeMapping, // { sourceStartUs, sourceEndUs, outputStartUs, outputEndUs }
  AudioDecodeOptions, // decode options for createOfflineAudioBufferFromFile
  DecodeProgressEvent, // progress payload during decode
  PipelineAudioErrorCode, // string union of audio error codes
} from 'react-native-sherpa-onnx/audiobuffer';

import {
  isJsiAvailable, // check whether JSI path is available
} from 'react-native-sherpa-onnx/audiobuffer';
```

### Additional exported types

- `PipelineBufferHandle` — Handle of an offline or live audio buffer.
- `OfflineTransferFromLiveMode` — Transfer mode that uses full audio when the live buffer is spooled.
- `OfflineFromSamplesOptions` — Options for creating an offline audio buffer from samples.

---

## Error codes

- Import `AudioSaveErrorCode` as a type from `react-native-sherpa-onnx/audio` for the corresponding code strings.
- Import `DecodeErrorCode` as a type from `react-native-sherpa-onnx/audiobuffer` for the corresponding code strings.
- Import `EncodeErrorCode` as a type from `react-native-sherpa-onnx/audio` for the corresponding code strings.
- Import `PipelineAudioErrorCode` as a type from `react-native-sherpa-onnx/audiobuffer` for the corresponding code strings.
- Import `ProbeErrorCode` as a type from `react-native-sherpa-onnx/audio` for the corresponding code strings.

Asynchronous functions reject with an `Error` that has a `code` string property. Synchronous functions (the JSI sample transport such as `getOfflineAudioBufferSamplesSlice`, `copyOfflineAudioBufferSamplesInto`, `appendSamplesToLiveAudioBuffer`) throw an `Error` with the same `code` property and a message of the form `CODE: message`, so `error.code` works the same on both paths.

| Code | Meaning |
| --- | --- |
| `AUDIO_BUFFER_NOT_FOUND` | Referenced pipeline audio buffer id does not exist |
| `AUDIO_BUFFER_KIND_MISMATCH` | Buffer kind does not match the called API (offline vs live) |
| `AUDIO_INVALID_ARGUMENT` | Invalid buffer id/argument passed to API; for `createOfflineAudioBufferFromRanges` also a multi-channel source or no range left inside the source |
| `AUDIO_SAMPLE_RATE_MISMATCH` | `createOfflineAudioBufferFromDifference`: the two sources have different sample rates |
| `AUDIO_CHANNEL_COUNT_MISMATCH` | `createOfflineAudioBufferFromDifference`: the two sources have different channel counts |
| `AUDIO_SPOOL_UNAVAILABLE` | `createEmptyLiveAudioBuffer`: a requested spool file cannot be created or its header written (bad path, no permission, no space left); also `createOfflineAudioBufferFromRanges` could not get a spool file for its accumulator |
| `AUDIO_BUFFER_INVALIDATED` | The live buffer was moved into an offline buffer and its id is no longer valid |
| `AUDIO_TRANSFER_INVALID_STATE` | A move or transfer of a live buffer that is not finalized |
| `AUDIO_TRANSFER_CURSORS_ACTIVE` | A move or transfer while consumers still hold cursors on the live buffer |
| `AUDIO_BUFFER_SOURCE_MODIFIED` | A read, playback or save of an offline buffer that maps your file (see "Your spool file stays yours"): the file was changed in place after the buffer was created |
| `AUDIO_TRANSFER_SPOOL_UNAVAILABLE` | A move or transfer, or saving or visualizing a finished live buffer, whose live spool file is missing, unreadable or incomplete (a write to it failed: `info.spoolFailed`) |
| `AUDIO_FILE_WRITE_FAILED` | `createOfflineAudioBufferFromOffline` of a large buffer: its copy could not be written to a temporary file (storage full). A write to a path whose file an offline buffer maps and that cannot be replaced rejects with `FILEIO_WRITE_FAILED` (file operations, exports) or `AUDIO_SAVE_FILE_WRITE_FAILED` (audio saves) |
| `ORCHESTRATION_CANCELLED` | `createOfflineAudioBufferFromRanges` stopped through `signal` (`name: 'AbortError'`) |
| `DECODE_NOT_FOUND` | Source file not found or not accessible |
| `DECODE_OPEN_FAILED` | Input could not be opened/probed by native decode |
| `DECODE_NO_AUDIO_STREAM` | Input file/container has no audio stream |
| `DECODE_CODEC_UNSUPPORTED` | Codec could not be initialized/decoded |
| `DECODE_FAILED` | Decode loop failed while reading audio frames |
| `DECODE_RESAMPLE_FAILED` | Resample/downmix stage failed |
| `DECODE_CANCELLED` | Decode cancelled via `AbortSignal` or cancel call (`name: 'AbortError'`) |
| `DECODE_INTERNAL_ERROR` | Generic native decode failure |
| `DECODE_EMPTY` | Decoding produced no samples. |
| `DECODE_FORMAT_UNSUPPORTED` | This FFmpeg build has no demuxer for the container format of the source. |
| `DECODE_INVALID_SOURCE` | The source cannot be decoded (for example a non-seekable file descriptor). |
| `DECODE_UNSUPPORTED` | Decoding is not available in this build (FFmpeg is disabled). |
| `AUDIO_APPEND_CANCELLED` | An append that waited for room in the live buffer was cancelled. |
| `AUDIO_CURSOR_LAG_EXCEEDED` | A cursor fell behind the data the live buffer still retains. |
| `AUDIO_FILE_NOT_FOUND` | The file to ingest does not exist. |
| `AUDIO_INTERNAL_ERROR` | An unexpected native failure (for example when the microphone capture starts). |
| `AUDIO_JSI_NOT_INSTALLED` | The JSI bindings are not available (the native module is not installed). |
| `AUDIO_SPOOL_CREATE_FAILED` | The temporary spool for a file ingest could not be created. |
| `PROBE_DURATION_UNKNOWN` | The container does not report a duration. |
| `PROBE_FORMAT_UNSUPPORTED` | This FFmpeg build has no demuxer for the container format of the source. |
| `PROBE_INTERNAL_ERROR` | The native container probe failed unexpectedly. |
| `PROBE_INVALID_SOURCE` | The source cannot be probed (for example a non-seekable file descriptor). |
| `PROBE_NOT_FOUND` | No file path or file descriptor was given, or the file does not exist. |
| `PROBE_NO_AUDIO_STREAM` | The container has no audio stream. |
| `PROBE_OPEN_FAILED` | The container could not be opened. |
| `PROBE_STREAM_INFO_FAILED` | The stream information of the container could not be read. |
| `PROBE_UNSUPPORTED` | Probing is not available in this build (FFmpeg is disabled). |

---

## See also

- [Pipeline audio buffers — live / streaming](audiobuffer-streaming.md)
- [Offline STT](stt-offline.md)
- [PCM Player (`react-native-sherpa-onnx/pcm`)](pcm-player.md)

## Use case examples

<details>
<summary>Decode large audio once and reuse across multiple offline engines</summary>

```ts
const audio = await createOfflineAudioBufferFromFile(
  { kind: 'fs', path: '/tmp/meeting.wav' },
  { targetSampleRateHz: 16000, forceMono: true }
);

// Reuse `audio` for multiple offline passes (STT, alignment, enhancement, etc.).
// Release once all consumers are finished.
await releasePipelineAudioBuffer(audio);
```

</details>

<details>
<summary>Convert a finalized live session into an offline buffer</summary>

```ts
// `live` is a finalized live audio buffer from a long recording session.
// 'fullIfSpooled' moves the recording: `live` is invalid afterwards.
// Use mode: 'windowSnapshot' to copy the ring and keep `live`.
const snapshot = await createOfflineAudioBufferFromLive(live, {
  mode: 'fullIfSpooled',
});
const info = await getPipelineAudioBufferInfo(snapshot);
console.log(info.durationUs, info.sampleRate);
await releasePipelineAudioBuffer(snapshot);
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
