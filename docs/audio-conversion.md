# Audio (`react-native-sherpa-onnx/audio`)

## Introduction

Import from `react-native-sherpa-onnx/audio`. This page documents **save/encode**, **duration probe**, and **container probe**. Session/route coordination is in [audio-session.md](./audio-session.md).

Save/encode input can be either a pipeline audio buffer reference or a `FileSource`. Output is always a `FileDestination` from `react-native-sherpa-onnx/fileio`.

## Overview

Exports:

- `probeAudioFileDuration(source)` → `Promise<AudioFileDurationProbe | null>`
- `probeAudioFileContainer(source)` → `Promise<AudioFileContainerProbe | null>`
- `saveAudioAsFile(input, output, format, options?)` → `Promise<ResolvedFileRef>`
- `saveAudioAsWav16k(input, output)` → `Promise<ResolvedFileRef>`
- `AudioOutputFormat`
- `AudioSaveInput`
- `SaveAudioOptions`
- `AudioSaveProgressEvent`
- `AudioSaveErrorCode`
- `AudioSaveErrorCodeValue`

Key behavior:

- Input accepts either `PipelineAudioBufferIdSource` or `FileSource`.
- Output accepts any `FileDestination` kind supported by the current platform.
- Live buffers must be finalized before saving.
- Buffer contents are never modified by save operations.
- Returns a `ResolvedFileRef` describing the actual written output location.
- WAV uses a direct native fast path; lossy formats use the shared encode pipeline.
- `onProgress` receives `encode` events while the encoder runs and one `finalize` event at 100 % before the promise resolves (see [Progress and cancellation](#progress-and-cancellation)).
- Saves run on a native background thread. Several saves can run at the same time, and other buffer calls are not blocked while a save runs.

## Quick start

### Offline buffer to MP3

```ts
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

const buf = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/tmp/in.wav' });
try {
  const ref = await saveAudioAsFile(
    buf,
    { kind: 'fs', path: '/tmp/out.mp3' },
    'mp3',
    { outputSampleRateHz: 44100, quality: 'high' }
  );
  console.log('Written to:', ref);
} finally {
  await releasePipelineAudioBuffer(buf).catch(() => {});
}
```

### File-to-file encode without creating a buffer

```ts
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

const ref = await saveAudioAsFile(
  { kind: 'fs', path: '/tmp/in.wav' },
  { kind: 'fs', path: '/tmp/out.opus' },
  'opus',
  { quality: 'medium' }
);
```

### Finalized live buffer to FLAC

```ts
import {
  createEmptyLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

const live = await createEmptyLiveAudioBuffer({ sampleRate: 44100 });
await startMicToLiveAudioBuffer(live);
// recording...
await stopMicToLiveAudioBuffer();
const finished = await finalizeLiveAudioBuffer(live);
console.log(finished.info.durationUs);

try {
  await saveAudioAsFile(live, { kind: 'fs', path: '/tmp/recording.flac' }, 'flac');
} finally {
  await releasePipelineAudioBuffer(live).catch(() => {});
}
```

### Save to WAV 16 kHz

```ts
import { saveAudioAsWav16k } from 'react-native-sherpa-onnx/audio';

await saveAudioAsWav16k(buffer, { kind: 'fs', path: '/tmp/stt_input.wav' });
```

### Save to SAF directory on Android

```ts
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

const ref = await saveAudioAsFile(
  buffer,
  {
    kind: 'contentTree',
    treeUri: safDirUri,
    filename: 'speech.wav',
    mimeType: 'audio/wav',
  },
  'wav'
);

console.log(ref); // { kind: 'contentUri', uri: 'content://...' }
```

### Progress and cancellation

```ts
import { saveAudioAsFile } from 'react-native-sherpa-onnx/audio';

const controller = new AbortController();

const ref = await saveAudioAsFile(
  buffer,
  { kind: 'fs', path: '/tmp/out.mp3' },
  'mp3',
  {
    outputSampleRateHz: 44100,
    bitrate: 128,
    signal: controller.signal,
    onProgress: (event) => {
      console.log(event.phase, event.percent);
    },
  }
);
```

`onProgress` receives an `AudioSaveProgressEvent` with a per-operation `operationId`, current `phase`, frame counters, and percent:

- `encode`: sent while frames are written to the encoder. `framesProcessed` counts frames written so far and `totalFramesEstimate` the frames that will be written (whole input, or the sum of `ranges`). `percent` is `framesProcessed / totalFramesEstimate`, at most 99. Native code sends an event only when the percent moved by at least 1 or 100 ms passed, so a long save sends about 100 events.
- `finalize`: sent once with `percent: 100` when the file is complete, before the promise resolves. `framesProcessed` and `totalFramesEstimate` are both the number of frames written.
- `percent` never goes back. A failed or cancelled save sends no `finalize` event.
- `decode` is part of the type but is not sent at present. A `FileSource` reports `encode` progress like a buffer. Without `ranges` the file is decoded first, so the first `encode` event comes after the decode.

Aborting `signal` stops a running save on both platforms; the promise then rejects with `AUDIO_SAVE_CANCELLED`.

### Multi-range export

Pass `ranges` to concatenate selected time spans natively (no JS `Float32Array` merge). Works for offline/live buffers and `FileSource` inputs.

```ts
await saveAudioAsFile(buffer, { kind: 'fs', path: '/tmp/clips.wav' }, 'wav', {
  ranges: [
    { fromUs: 0, toUs: 1_500_000 },
    { fromUs: 4_000_000, toUs: 5_200_000 },
  ],
});
```

Times are in µs and `toUs` is exclusive. Both boundaries map to the first frame at or after
that time, with a small floating-point tolerance, and are clamped to the available audio.
A reported segment from 0 to 62 µs at 16 kHz selects one frame. Overlapping or touching
selections are merged.

## API reference

### `saveAudioAsFile(input, output, format, options?)`

Save an audio buffer or source file to the requested output format.

```ts
export function saveAudioAsFile(
  input: AudioSaveInput,
  output: FileDestination,
  format: AudioOutputFormat,
  options?: SaveAudioOptions,
): Promise<ResolvedFileRef>;
```

Parameters:

- `input`: `AudioSaveInput`
  - `PipelineAudioBufferIdSource` for offline or finalized live buffers
  - `FileSource` for direct file-to-file encode without buffer allocation
- `output`: `FileDestination`
- `format`: `AudioOutputFormat`
- `options`: `SaveAudioOptions`
  - `outputSampleRateHz?: number`
  - `quality?: 'low' | 'medium' | 'high'`
  - `bitrate?: number`
  - `ranges?: ReadonlyArray<AudioTimeRange>` (`{ fromUs, toUs }`) — optional half-open µs ranges concatenated natively (omitted/empty = full input; overlapping/touching merged)
  - `signal?: AbortSignal`
  - `onProgress?: (event: AudioSaveProgressEvent) => void`

Returns:

- `Promise<ResolvedFileRef>`

### `saveAudioAsWav16k(input, output)`

Shortcut for:

```ts
saveAudioAsFile(input, output, 'wav', { outputSampleRateHz: 16000 })
```

Use this for STT-ready 16 kHz mono WAV output.

### `probeAudioFileDuration(source)`

Read file duration from container metadata only (WAV header or FFmpeg demux) — no PCM decode, no offline buffer. Use for usage estimates or planners before `createOfflineAudioBufferFromFile`.

```ts
export type AudioFileDurationProbe = {
  durationUs: number; // from the WAV frames, or the container
  isExact: boolean;
};

export async function probeAudioFileDuration(
  source: FileSource
): Promise<AudioFileDurationProbe | null>;
```

- `source`: `FileSource` from `react-native-sherpa-onnx/fileio` (`fs`, `contentUri`, … — same resolver as decode).
- Returns `null` on failure (wrapper swallows native `PROBE_*` rejections).
- `isExact`: `true` for WAV header math or stream/container duration; `false` when estimated from file size + bitrate.

The WAV header fast path skips RIFF chunk padding and reports an exact 0 µs for a valid empty
`data` chunk. Mono PCM16 and float32 WAV metrics can be read without decoding samples.
For truncated data or a streaming size marker, the fast path reads only complete frames present
in the file. WAV output and live spools keep writing if the payload outgrows RIFF's 32-bit sizes.
The header then describes the largest whole-frame prefix it can represent, at most
`UINT32_MAX - 36` data bytes.

### `probeAudioFileContainer(source)`

Read the detected **container format** and **primary audio codec** from file content (WAV header or FFmpeg demux). No PCM decode and no offline buffer allocation.

Use this to compare probe results against a filename extension, an allowlist, or other rules **in your app** — the SDK only returns neutral metadata (`inputFormatName`, `codecName`).

```ts
export type AudioFileContainerProbe = {
  /** FFmpeg `iformat->name`, e.g. `ogg`, `mp3`, `mov`, `matroska`, `wav`. */
  inputFormatName: string;
  /** Primary audio codec short name, e.g. `opus`, `aac`, `mp3`, `pcm_s16le`. */
  codecName: string;
};

export async function probeAudioFileContainer(
  source: FileSource
): Promise<AudioFileContainerProbe | null>;
```

- `source`: `FileSource` from `react-native-sherpa-onnx/fileio` (`fs`, `contentUri`, … — same resolver as decode).
- Returns `null` on failure (wrapper swallows native `PROBE_*` rejections).
- Container probe uses FFmpeg **content sniffing only** (auto-probe); it does **not** open via the filename extension demuxer first, so a mislabeled `.mp3` that is really Ogg/Opus is reported as `ogg` + `opus`, not `mp3` + `mp3`.
- Common result pairs (illustrative, not exhaustive): `wav` + `pcm_s16le`; `mp3` + `mp3`; `ogg` + `opus`; `mov` + `aac`; `matroska` + `opus`.

For `contentUri` / `securityScoped` sources, optional `displayName` on `FileSource` supplies a path extension hint when the resolved temp path has none:

```ts
await probeAudioFileContainer({
  kind: 'contentUri',
  uri: contentUri,
  displayName: 'recording.mp3',
});
```

Related decode option (optional, default `true`): `allowDemuxerAutoProbe` on `AudioDecodeOptions` / `FileIngestOptions`. When `false`, `avformat_open_input` does not fall back to auto-probe after the extension-specific demuxer fails (stricter open behavior; may reject files that only open via content sniffing).

## Formats

Input: pipeline buffer **or** `FileSource` (same decode list as [audiobuffer-offline.md](audiobuffer-offline.md#formats)). Live must be finalized. Sniff is by container, not extension. No FFmpeg: non-WAV (and WAV resample) reject.

| Output `AudioOutputFormat` | Codec | Container | Rate (`0` = default) | Bitrate |
| --- | --- | --- | --- | --- |
| `wav` | PCM **s16le** | WAV | 0 = source; explicit resample | ignored |
| `flac` | FLAC | FLAC | 0 = source | ignored |
| `mp3` | **libshine** | MP3 | 0 → **44100**; allowed 32000, 44100, 48000 | quality low/med/high = **64/128/192** kbps; `bitrate` kbps overrides |
| `m4a` | AAC | MP4 (major brand `M4A `) | 0 = source | 64/128/192 |
| `aac` | AAC | ADTS (raw `.aac`) | 0 = source | 64/128/192 |
| `opus` / `ogg` / `webm` / `mkv` | **libopus** | ogg / webm / matroska | 0 → **48000**; allowed 8000, 12000, 16000, 24000, 48000 | 24/64/128 |

Out of scope: ALAC (not in public `AudioOutputFormat`), video encode.

The container is chosen from `format`, not from the file name, so the output path can have any extension. `aac` needs FFmpeg's `adts` muxer, which the SDK's prebuilt FFmpeg includes; with a custom FFmpeg build without it, `aac` rejects with `AUDIO_SAVE_ENCODE_FAILED: ENCODE_FORMAT_UNSUPPORTED: … adts …` (use `m4a`).

## Sample-rate semantics

- `wav`: `0` uses the source sample rate; explicit values resample.
- `mp3`: `0` uses `44100`; allowed: `32000`, `44100`, `48000`.
- `opus`, `webm`, `mkv`, `ogg`: `0` uses `48000`; allowed: `8000`, `12000`, `16000`, `24000`, `48000`.
- `flac`, `aac`, `m4a`: `0` uses the source sample rate; explicit values resample.

## Quality and bitrate

- `bitrate` is interpreted as kbps and overrides `quality` when both are set.
- `quality` is mapped per codec:
  - MP3 and AAC: `low=64`, `medium=128`, `high=192`
  - Opus: `low=24`, `medium=64`, `high=128`
- `quality` and `bitrate` are ignored for `wav` and `flac`.

### `normalizeAudioTimeRanges(ranges?)`

```ts
function normalizeAudioTimeRanges(
  ranges?: ReadonlyArray<AudioTimeRange> | null
): AudioTimeRange[] | undefined;
```

```ts
import { normalizeAudioTimeRanges } from 'react-native-sherpa-onnx/audio';
const ranges = normalizeAudioTimeRanges([{ fromUs: 0, toUs: 1_000_000 }]);
```

Use to preview the sorted, merged ranges before exporting. Overlapping and adjacent half-open ranges merge. An empty input gives `undefined` for the full input. Invalid bounds throw `AUDIO_SAVE_INVALID_RANGE`.

## Types and constants

```ts
import {
  probeAudioFileDuration,
  probeAudioFileContainer,
  saveAudioAsFile,
  saveAudioAsWav16k,
  AudioSaveErrorCode,
} from 'react-native-sherpa-onnx/audio';

import type {
  AudioFileDurationProbe,
  AudioFileContainerProbe,
  AudioOutputFormat,
  AudioSaveInput,
  SaveAudioOptions,
  AudioSaveProgressEvent,
  AudioSaveErrorCodeValue,
} from 'react-native-sherpa-onnx/audio';
```

## Error codes

Promise rejections use `AUDIO_SAVE_*` codes:

| Error code | Explanation |
| --- | --- |
| `AUDIO_SAVE_BUFFER_NOT_FOUND` | The referenced audio buffer does not exist in the native registry. |
| `AUDIO_SAVE_BUFFER_NOT_FINALIZED` | A live buffer is still recording and must be finalized first. |
| `AUDIO_SAVE_BUFFER_INVALIDATED` | A live buffer became invalid after transfer/disposal and can no longer be saved. |
| `AUDIO_SAVE_BUFFER_EMPTY` | The resolved input contains zero samples, or selected `ranges` yield zero frames. |
| `AUDIO_SAVE_SOURCE_NOT_FOUND` | A `FileSource` input could not be resolved or decoded. |
| `AUDIO_SAVE_UNSUPPORTED_FORMAT` | The requested output format is not supported. |
| `AUDIO_SAVE_INVALID_SAMPLE_RATE` | `outputSampleRateHz` is invalid for the selected codec. |
| `AUDIO_SAVE_INVALID_RANGE` | A range is NaN or inverted (`toUs` must be greater than `fromUs`). |
| `AUDIO_SAVE_ENCODE_FAILED` | Native decode or encode processing failed. |
| `AUDIO_SAVE_FILE_WRITE_FAILED` | The destination file could not be written. |
| `AUDIO_SAVE_DESTINATION_INVALID` | Destination resolution produced an invalid output path. |
| `AUDIO_SAVE_CANCELLED` | The operation was cancelled via `AbortSignal` (`name: 'AbortError'`). |
| `ENCODE_ALREADY_FINISHED` | An encode session was written to after it finished. |
| `ENCODE_CANCELLED` | The encode was cancelled. |
| `ENCODE_CODEC_INIT_FAILED` | The encoder could not be allocated or opened. |
| `ENCODE_CODEC_NOT_FOUND` | The encoder for the requested format is not part of this FFmpeg build. |
| `ENCODE_FFMPEG_UNAVAILABLE` | FFmpeg is not available in this build. |
| `ENCODE_FILE_OPEN_FAILED` | The output file could not be opened for writing. |
| `ENCODE_FILE_WRITE_FAILED` | Writing the output file failed. |
| `ENCODE_FORMAT_INIT_FAILED` | The output container or stream could not be created. |
| `ENCODE_FORMAT_UNSUPPORTED` | This FFmpeg build has no muxer for the requested output format. |
| `ENCODE_INVALID_CHANNEL_COUNT` | The input channel count is invalid. |
| `ENCODE_INVALID_SAMPLE_RATE` | The input sample rate is invalid. |
| `ENCODE_INVALID_SESSION` | The encode session is not initialized. |
| `ENCODE_NO_OUTPUT_PATH` | No output path was resolved. |
| `ENCODE_RESAMPLE_INIT_FAILED` | The resampler could not be initialized. |
| `ENCODE_RESAMPLE_UNAVAILABLE` | Resampling needs FFmpeg, which is not available in this build. |

Use `AudioSaveErrorCode` from `react-native-sherpa-onnx/audio` for stable comparisons.

## Platform notes

- Android and iOS both expose the same `saveAudioAsFile` / `saveAudioAsWav16k` API.
- Android `contentUri` and `contentTree` outputs use a seekable fd when possible, with temp-file fallback if a provider cannot support direct output.
- iOS output remains path-based through `fs`, `app`, and `securityScoped` destinations.
- Releasing a buffer while it is being saved does not crash. On iOS an offline buffer stays readable until the save ends, so the save completes. On Android the save rejects with `AUDIO_SAVE_BUFFER_NOT_FOUND`. A live buffer released during the save can make the save fail on both platforms.
- If FFmpeg is disabled, formats that require the FFmpeg backend reject at runtime. See [disable-ffmpeg.md](disable-ffmpeg.md).

## Related

- [audio-session.md](audio-session.md)
- [audiobuffer-offline.md](audiobuffer-offline.md)
- [audiobuffer-streaming.md](audiobuffer-streaming.md)
- [fileio.md](fileio.md)
- [disable-ffmpeg.md](disable-ffmpeg.md)

## Use case examples

<details>
<summary>Normalize user-uploaded media to STT-friendly WAV 16 kHz output</summary>

```ts
const wavRef = await saveAudioAsWav16k(
  { kind: 'fs', path: '/tmp/uploaded-video-audio.m4a' },
  { kind: 'fs', path: '/tmp/stt-input.wav' }
);

console.log(wavRef);
```

</details>

<details>
<summary>Export finalized live recording to compressed Opus with progress UI</summary>

```ts
const exported = await saveAudioAsFile(
  liveBuffer,
  { kind: 'fs', path: '/tmp/recording.opus' },
  'opus',
  {
    quality: 'medium',
    onProgress: (event) => console.log(event.phase, event.percent),
  }
);

console.log(exported);
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
