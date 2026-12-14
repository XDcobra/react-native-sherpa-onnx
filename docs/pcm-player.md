# PCM Player (Pipeline Audio Buffers)

## Introduction

Play mono float audio from pipeline buffers (offline or live) via native audio backends.

Import from `react-native-sherpa-onnx/pcm`.

## Quick start

### Offline buffer (file -> buffer -> player)

```ts
import { createOfflineAudioBufferFromFile } from 'react-native-sherpa-onnx/audiobuffer';
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm';
import {
  listAvailableInputDevices,
  listAvailableOutputDevices,
  setPipelineAudioRoutePreference,
} from 'react-native-sherpa-onnx/audio';

const audioBuffer = await createOfflineAudioBufferFromFile({
  kind: 'fs',
  path: '/path/to/audio.wav',
});

// Optional: set global input/output preference before creating the player.
// See: [Pipeline Audio Session Coordination](audio-session.md)
const inputDevices = await listAvailableInputDevices();
const outputDevices = await listAvailableOutputDevices();
const preferredInput = inputDevices.find((d) => d.kind === 'built_in_mic') ?? inputDevices[0];
const preferredOutput =
  outputDevices.find((d) => d.kind === 'built_in_speaker') ?? outputDevices[0];

await setPipelineAudioRoutePreference({
  ...(preferredInput ? { inputDeviceId: preferredInput.id } : {}),
  ...(preferredOutput ? { outputDeviceId: preferredOutput.id } : {}),
});

const player = await createPcmPlayer(audioBuffer, {
  onEnded: (e) => {
    console.log('Playback ended', e.playerId, e.bufferId);
  },
});

await player.pause();
await player.seekTo(1_200_000);
await player.resume();
await player.restart();
const { state, positionUs } = await player.getStatus();
console.log('Position', state, positionUs);
await player.destroy();
```

### Live buffer (streaming append/finalize)

```ts
import {
  createEmptyLiveAudioBuffer,
  appendSamplesToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm';

const live = await createEmptyLiveAudioBuffer({ sampleRate: 22050 });
const player = await createPcmPlayer(live, {
  onEnded: () => {
    // Fired only after live buffer is finalized and playback reaches true EOF.
  },
});

appendSamplesToLiveAudioBuffer(live, myFloat32Chunk, 22050);
appendSamplesToLiveAudioBuffer(live, myFloat32Chunk2, 22050);

// Marks EOS for the source, does not destroy the player.
const finished = await finalizeLiveAudioBuffer(live);
console.log(finished.info.durationUs);
```

## API reference

### `createPcmPlayer(audioBuffer, options?)`

```ts
function createPcmPlayer(
  audioBuffer:
    | OfflineAudioBufferRef
    | LiveAudioBufferRef
    | OfflineBufferHandle
    | LiveBufferHandle
    | string,
  options?: {
    volume?: number;
    startAtUs?: number;
    autoplay?: boolean;
    onEnded?: (event: { playerId: string; bufferId: string }) => void;
    onPosition?: (event: {
      playerId: string;
      bufferId: string;
      positionUs: number;
    }) => void;
  }
): Promise<PcmPlayer>;
```

```ts
const player = await createPcmPlayer(audioBuffer, { onPosition: (e) => setPlayhead(e.positionUs) });
```

Plays an offline or live pipeline audio buffer through the device output, for listening to a decoded file, a TTS result or a recording while it grows. A finished live buffer can be played. By default it starts at once from the start of the buffer; `startAtUs` and `autoplay` change where and whether it starts. Positions are microseconds from the start of the buffer.

**`options`** (`PcmPlayerOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `volume` | `1.0` | Volume scale in `[0, 1]`. |
| `startAtUs` | start of buffer | Start position (µs). The player seeks here before any audio is played. Clamped like `seekTo` (offline: the buffer's length; live: retained ring window). Must be finite and `>= 0`, else rejects with `PCM_PLAYER_INVALID_CONFIG`. |
| `autoplay` | `true` | `false` creates the player paused at `startAtUs`; `resume()` starts it. |
| `onEnded` | — | `PcmPlayerEndedEvent`; called once when a playback run reaches the end. |
| `onPosition` | — | `PcmPlayerPositionEvent`; native playhead push while playing (~50 ms). Prefer this over polling `getStatus` for UI. |

To choose the playback device, enumerate devices via `react-native-sherpa-onnx/audio` and set `outputDeviceId` through `setPipelineAudioRoutePreference(...)`.

Start paused at a position, then play:

```ts
const player = await createPcmPlayer(audioBuffer, {
  startAtUs: 12_500_000,
  autoplay: false,
  onPosition: (event) => console.log('pos', event.positionUs), // first event: ~12500000
});

// Later: playback starts at 12.5 s; nothing before it is heard.
await player.resume();
```

### `player.pause()`

```ts
function pause(): Promise<void>;
```

```ts
await player.pause();
```

Stops the output and keeps the position; no `onPosition` events fire while paused. `getStatus()` reports the same position for as long as the player stays paused (the call resolves once the output has settled, a few ms after the request).

Pausing a paused player resolves without an error and changes nothing.

### `player.resume()`

```ts
function resume(): Promise<void>;
```

```ts
await player.resume();
```

Continues from the current position (also the start of a player created with `autoplay: false`).

Resuming a player that already plays resolves without an error and changes nothing (the playback does not restart or stutter).

### `player.seekTo(positionUs)`

```ts
function seekTo(positionUs: number): Promise<void>;
```

```ts
await player.seekTo(1_200_000);
```

Jumps to a position (µs) for a scrubber or skip buttons; play / pause intent is kept. Clamping and the live-buffer window: [Playback Semantics](#playback-semantics).

### `player.restart()`

```ts
function restart(): Promise<void>;
```

```ts
await player.restart();
```

Plays again from the start (live buffer: the oldest retained sample) and clears the ended state. It plays whatever the state was: after the end, while playing and while paused (unlike `seekTo`, it does not keep a pause).

### `player.getStatus()`

```ts
function getStatus(): Promise<PcmPlayerStatus>;
// { playerId, bufferId, state: 'playing' | 'paused' | 'ended', positionUs }
```

```ts
const { state, positionUs } = await player.getStatus();
```

The player's state (`paused` also before the first play) and its playback position in microseconds.

### `player.destroy()`

```ts
function destroy(): Promise<void>;
```

```ts
await player.destroy();
```

Stops playback and frees the native player; the buffer stays valid. Later calls reject with `PCM_PLAYER_DESTROYED`.

## Playback Semantics

### Start position and autoplay

- `startAtUs` is applied before the first audio is written (Android) or scheduled (iOS), so nothing before it is heard and the first `onPosition` event reports `startAtUs`, not 0.
- `startAtUs` is clamped like `seekTo`; a `startAtUs` at or past the end behaves like a seek to the end.
- With `autoplay: false` the player is created paused: `getStatus()` reports `paused` at `startAtUs`, no `onPosition` events fire, and `resume()` starts playback from `startAtUs`. `seekTo` while paused keeps it paused.
- Without `startAtUs` a live buffer starts where a new read cursor starts (the oldest sample it can read).

### Offline buffer

- `seekTo(positionUs)` is clamped to the buffer's length.
- Seek preserves prior play/pause intent (seek while paused stays paused).
- Seeking to exact EOF is valid and may lead to immediate `onEnded` when resumed.
- `onEnded` fires once per playback run.
- `onPosition` emits only while PLAYING; pause stops ticks.
- `restart()` resets to the beginning, clears the ended state and plays (also from `ended` and from `paused`).

### Live buffer

- While recording, seek is only valid inside the currently retained ring window.
- Out-of-range seek rejects with `PCM_PLAYER_SEEK_OUT_OF_RANGE`.
- `onEnded` does not fire while recording.
- `onEnded` fires after `finalizeLiveAudioBuffer(...)` and true EOF is reached.
- `onPosition` follows the same PLAYING-only rule as offline (silent while recording if paused).
- `restart()` seeks to oldest currently available retained sample.

## JS Events

Create-time callbacks on `createPcmPlayer` (wired to native `pcmPlayerEnded` / `pcmPlayerPosition`). Prefer these over pulling `getStatus` in a JS timer.

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onEnded` | `PcmPlayerEndedEvent` | playback run reaches true EOF | Once per run; after live finalize + drain for live buffers |
| `onPosition` | `PcmPlayerPositionEvent` | while native state is PLAYING (~50 ms) | Stops on pause/destroy; resume restarts ticks |

Shapes: [Types and constants](#types-and-constants).

```ts
const player = await createPcmPlayer(audioBuffer, {
  onEnded: (e) => console.log('ended', e.playerId, e.bufferId),
  onPosition: (e) => {
    // Drive UI playhead from native pushes — no setInterval polling.
    console.log(e.positionUs);
  },
});
```

## Error codes

| Code | Meaning |
| --- | --- |
| `PCM_PLAYER_NOT_FOUND` | Player id not found in native registry |
| `PCM_PLAYER_INVALID_CONFIG` | Invalid create options (for example a negative or non-finite `startAtUs` or seek position, or a non-boolean `autoplay`) or the native backend could not be set up |
| `PCM_PLAYER_BUFFER_NOT_FOUND` | `createPcmPlayer`: the buffer id is empty, unknown or released |
| `PCM_PLAYER_BUFFER_KIND_MISMATCH` | `createPcmPlayer`: the id names a buffer of another kind |
| `PCM_PLAYER_CHANNEL_COUNT_MISMATCH` | `createPcmPlayer`: the buffer is not mono |
| `PCM_PLAYER_DESTROYED` | A method was called after `destroy()` |
| `PCM_PLAYER_SEEK_OUT_OF_RANGE` | Seek target is outside current playable range |
| `PCM_PLAYER_FAILED` | A native call failed (create, pause, resume, seek, restart, status read, output-device enumeration) |
| `AUDIO_BUFFER_NOT_FOUND` | An offline buffer was released while the player played it (playback then ends like `AUDIO_BUFFER_SOURCE_MODIFIED` on both platforms: the player stays registered and every later call rejects with this code until you call `destroy()`) |
| `AUDIO_BUFFER_INVALIDATED` | A live buffer was moved into an offline buffer before playback could start (an id released before that is `PCM_PLAYER_BUFFER_NOT_FOUND`), or while `seekTo` / `restart` restarted it (the call rejects with this code instead of `PCM_PLAYER_FAILED`), or while it was playing (playback ends like `AUDIO_BUFFER_SOURCE_MODIFIED` on both platforms: the player stays registered and every later call rejects with this code until you call `destroy()`). A move while a player reads the live buffer is refused instead (`AUDIO_TRANSFER_CURSORS_ACTIVE`), so in practice this is a release of a buffer that was still recording. A finished recording is played to its end, also when its id is released meanwhile (the player holds the samples), and then ends normally, on both platforms |
| `AUDIO_CURSOR_LAG_EXCEEDED` | A live player fell behind the retained ring window (the buffer overwrote samples the player had not read yet, or its spool failed while the player lagged); playback ends like `AUDIO_BUFFER_INVALIDATED`: the player stays registered and every later call rejects with this code until you call `destroy()` |
| `AUDIO_BUFFER_SOURCE_MODIFIED` | An offline buffer that maps your file (see [audiobuffer-offline.md](audiobuffer-offline.md)) was changed in place; playback ends, the player stays registered and every later call on it (`pause`, `resume`, `seekTo`, `restart`, `getStatus`) rejects with this code on both platforms until you call `destroy()` |
| `AUDIO_INVALID_ARGUMENT` | Audio buffer id is malformed |
| `PCM_PLAYER_OUT_OF_MEMORY` | Not enough memory for offline playback buffering. Use a streaming playback path for large audio inputs; for other large offline workloads, see the segmentation engine ([segmentation-engine.md](./segmentation-engine.md)). Native reject text references the same doc path. |
| `PCM_PLAYER_BUFFER_NOT_RECORDING` | The live audio buffer is already finalized. |
| `PCM_PLAYER_SAMPLE_RATE_MISMATCH` | The buffer has a sample rate the player does not accept. |

Other error codes may surface from dependent audio/session layers when playback pipelines are composed with additional modules.

## Types and constants

```ts
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm'; // create pipeline-buffer based PCM player

import type {
  PcmPlayer, // player handle with pause/resume/seek/restart/destroy
  PcmPlayerOptions, // create options (volume, startAtUs, autoplay, onEnded, onPosition)
  PcmPlayerAudioBuffer, // accepted audio-buffer id source for player input
  PcmPlayerEndedEvent, // onEnded callback payload
  PcmPlayerPositionEvent, // onPosition callback payload
  PcmPlayerStatus, // getStatus() result { playerId, bufferId, state, positionUs }
} from 'react-native-sherpa-onnx/pcm';
```

| Type | Description |
| --- | --- |
| `PcmPlayer` | Session handle: `pause`, `resume`, `seekTo`, `restart`, `getStatus`, `destroy` |
| `PcmPlayerOptions` | `{ volume?, startAtUs?, autoplay?, onEnded?, onPosition? }` |
| `PcmPlayerAudioBuffer` | Offline/live ref, handle, or raw `bufferId` string |
| `PcmPlayerEndedEvent` | `{ playerId, bufferId }` — see [JS Events](#js-events) |
| `PcmPlayerPositionEvent` | `{ playerId, bufferId, positionUs }` — see [JS Events](#js-events) |
| `PcmPlayerStatus` | `{ playerId, bufferId, state, positionUs }` — `getStatus()` |

## Architecture Notes

PCM player reads directly from native pipeline buffers; PCM sample data is not marshaled through JS during playback.

| | Android | iOS |
|---|---------|-----|
| Backend | `AudioTrack` | `AVAudioEngine` + `AVAudioPlayerNode` |
| EOS signaling | Drain + playback-head completion | Scheduled-buffer completion callbacks |
| Live playback | Cursor-based ring-buffer draining | Cursor-based ring-buffer draining |

## See also

- [Offline Audio Buffers](audiobuffer-offline.md)
- [Live / Streaming Audio Buffers](audiobuffer-streaming.md)
- [Pipeline Audio Session Coordination](audio-session.md)

## Use case examples

<details>
<summary>Seek forward and backward on an OfflineAudioBuffer</summary>

```ts
const player = await createPcmPlayer(offlineAudioOut, { volume: 1.0 });

// Jump forward to preview a later section.
await player.seekTo(8_000_000);
await player.resume();

// Move backward from current position.
const { positionUs } = await player.getStatus();
const backTargetUs = Math.max(0, positionUs - 3_000_000);
await player.seekTo(backTargetUs);

// Jump forward again.
await player.seekTo(backTargetUs + 5_000_000);

await player.pause();
await player.destroy();
```

</details>

<details>
<summary>Switch between two buffers at the same position</summary>

```ts
// Compare two renderings of the same audio: keep the position, swap the buffer.
let player = await createPcmPlayer(bufferA);

async function switchTo(nextBuffer: OfflineAudioBufferRef) {
  const { positionUs } = await player.getStatus();
  await player.destroy();
  // Starts at positionUs at once; nothing from 0 is heard.
  player = await createPcmPlayer(nextBuffer, { startAtUs: positionUs });
}

await switchTo(bufferB);
```

To prepare the next player while playback is paused, pass `autoplay: false` and call `resume()` when the user presses play.

</details>

<details>
<summary>Seek forward and backward on a LiveAudioBuffer</summary>

```ts
import {
  createEmptyLiveAudioBuffer,
  appendSamplesToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm';

const live = await createEmptyLiveAudioBuffer({ sampleRate: 22050 });
appendSamplesToLiveAudioBuffer(live, chunkA, 22050);
appendSamplesToLiveAudioBuffer(live, chunkB, 22050);

const player = await createPcmPlayer(live, {
  onEnded: (e) => console.log('ended', e.playerId, e.bufferId),
});

await player.resume();

// Seek forward inside the currently retained live window.
const posNow = (await player.getStatus()).positionUs;
await player.seekTo(posNow + 1_000_000);

// Seek backward inside the currently retained live window.
const posAfterForward = (await player.getStatus()).positionUs;
await player.seekTo(Math.max(0, posAfterForward - 1_500_000));

// After source finalization, playback can drain to true EOF and emit onEnded.
await finalizeLiveAudioBuffer(live); // returns LiveAudioBufferFinishedRef with fresh info
```

Note: live seek targets must remain inside the currently retained ring window. If the target falls outside that range, native rejects with `PCM_PLAYER_SEEK_OUT_OF_RANGE`.

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.

