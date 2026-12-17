# Audio mixer (`react-native-sherpa-onnx/audiomix`)

## Introduction

A native mixer for editors: several clips (audio files, AudioBuffers, the sound of a video) placed on one timeline, with per-clip gain, fades, automation, mutes, pan and speed, plus ducking and crossfades. The same mix plays live (the plan can change while it plays), renders to an AudioBuffer or a file, is the sound of a [video preview](videopreview.md), and is the sound of `exportVideo` (`audio: { mix }`).

**Import path:** `react-native-sherpa-onnx/audiomix`

The sources and the mixed audio stay in native memory. JavaScript sends the plan and gets small values back (ids, lengths, levels, status).

---

## Concepts

| Term | What it is |
| --- | --- |
| **Plan** (`MixPlan`) | A description: clips, ducking rules, crossfades, the mix rate and the channel count. `createAudioMixer` prepares it; `updatePlan` replaces it. See [Mix plan](#mix-plan). |
| **Clip** (`MixClip`) | `[sourceInUs, sourceOutUs)` of a source, placed at `startUs` on the mix timeline. Clip times (gain points, mute ranges) are relative to the clip's start, so they move with the clip. |
| **Mix timeline** | Starts at 0 and ends at `durationUs`, or where the last clip ends. Every time is put on the frame grid of the mix rate once, so clips that meet in µs meet in frames, with no gap and no overlap. |
| **Sources** | Files, offline AudioBuffers (mono or stereo) and the audio track of an offline VideoBuffer. They are prepared once per mixer at the mix rate (only the ranges of a video the plan uses are decoded); the plans of one mixer share them. |

```mermaid
flowchart LR
  F[Audio files] --> S[Sources at the mix rate<br/>native memory]
  B[AudioBuffers] --> S
  V[Video tracks<br/>used ranges] --> S
  P[MixPlan from JS] --> C[Prepared plan]
  S --> C
  C --> L[Live output]
  C --> R[renderToBuffer / renderToFile]
  C --> X[exportVideo audio: mix]
  C --> PV[Video preview sound]
```

---

## Quick start

```ts
import { createAudioMixer, type MixPlan } from 'react-native-sherpa-onnx/audiomix';
import { exportVideo } from 'react-native-sherpa-onnx/videobuffer';

const plan: MixPlan = {
  clips: [
    { id: 'music', source: { file: musicFile }, startUs: 0, gain: 0.8,
      fadeIn: { durationUs: 1_000_000, curve: 'equalPower' } },
    { id: 'voice', source: { buffer: voiceBuffer }, startUs: 2_000_000 },
    { id: 'clip', source: { video }, startUs: 10_000_000, sourceInUs: 4_000_000, sourceOutUs: 9_000_000 },
  ],
  ducking: [{ targets: ['music'], triggers: ['voice'], amountDb: -12 }],
};
const mixer = await createAudioMixer(plan);

await mixer.play();
// While it plays: lower the music, no restart.
await mixer.updatePlan({
  ...plan,
  clips: plan.clips.map((c) => (c.id === 'music' ? { ...c, gain: 0.5 } : c)),
});

const levels = await mixer.measureLevels([{ fromUs: 2_000_000, toUs: 4_000_000 }]);
await mixer.renderToFile({ kind: 'app', base: 'cache', path: 'mix.wav' }, 'wav');
await exportVideo(video, { kind: 'fs', path: '/tmp/out.mp4' }, 'mp4', { audio: { mix: mixer } });
await mixer.destroy();
```

Pattern: **describe the mix → create the mixer → play / change / render / export → destroy**.

---

## API reference

All signatures below are exported from `react-native-sherpa-onnx/audiomix`.

### `createAudioMixer(plan)`

```ts
function createAudioMixer(plan: MixPlan): Promise<AudioMixer>;
```

```ts
const mixer = await createAudioMixer({ clips: [{ id: 'a', source: { file }, startUs: 0 }] });
```

Checks the plan, prepares its sources and returns a mixer. `mixer.info` has the length and the crossfades as applied (`AudioMixerInfo`). The plan's fields are in [Mix plan](#mix-plan). Rejects with `AUDIO_MIX_INVALID_PLAN` (malformed plan) or `AUDIO_MIX_SOURCE_FAILED` (a source cannot be read).

### `mixer.updatePlan(plan)`

```ts
function updatePlan(plan: MixPlan): Promise<AudioMixerInfo>;
```

```ts
const info = await mixer.updatePlan({ ...plan, clips: nextClips });
```

Replaces the plan of an existing mixer, for an edit while it plays or before the next render. A playing mix takes the new plan without a restart, crossfaded over 10 ms, so a change never clicks. Sources the two plans share are kept, and a clip that stays unchanged is not prepared again. `sampleRate` and `channels` cannot change (`AUDIO_MIX_INVALID_PLAN`).

### `mixer.play()` / `mixer.pause()`

```ts
function play(): Promise<AudioMixerStatus>;
function pause(): Promise<AudioMixerStatus>;
```

```ts
await mixer.play();
```

Plays the mix through the device output. The first `play()` opens the output; `play()` after the end starts over. `play()` on a playing mix and `pause()` on one that is not playing (before the first `play()`, paused or ended) resolve without an error and change nothing. See [Playback semantics](#playback-semantics).

### `mixer.seekTo(positionUs)`

```ts
function seekTo(positionUs: number): Promise<AudioMixerStatus>;
```

```ts
await mixer.seekTo(12_000_000);
```

Moves the playhead of the live output, for scrubbing or a jump in the editor. Before the first `play()` it rejects with `AUDIO_MIX_OUTPUT_FAILED`.

### `mixer.setVolume(volume)`

```ts
function setVolume(volume: number): Promise<AudioMixerStatus>;
```

```ts
await mixer.setVolume(0.5);
```

Output volume (`0`–`1`) of the live output only; renders and exports do not change. Before the first `play()` it rejects with `AUDIO_MIX_OUTPUT_FAILED`.

### `mixer.renderToBuffer(options?)`

```ts
function renderToBuffer(options?: { fromUs?: number; toUs?: number }): Promise<OfflineAudioBufferRef>;
```

```ts
const mixed = await mixer.renderToBuffer({ fromUs: 0, toUs: 30_000_000 });
```

Renders `[fromUs, toUs)` (default: the whole mix) into a new offline AudioBuffer (interleaved when stereo), for STT, peaks or playback of the mix. Release it with `releasePipelineAudioBuffer`.

### `mixer.renderToFile(destination, format, options?)`

```ts
function renderToFile(
  destination: FileDestination,
  format: AudioOutputFormat,
  options?: { fromUs?: number; toUs?: number } & Omit<SaveAudioOptions, 'ranges'>
): Promise<ResolvedFileRef>;
```

```ts
await mixer.renderToFile({ kind: 'app', base: 'cache', path: 'mix.m4a' }, 'm4a');
```

Renders the mix and encodes it like [`saveAudioAsFile`](audio-conversion.md) (wav, flac, mp3, m4a, …; the same options, plus `fromUs` / `toUs`).

### `mixer.measureLevels(ranges)`

```ts
function measureLevels(ranges: Array<{ fromUs: number; toUs: number }>): Promise<MixLevels[]>;
```

```ts
const [level] = await mixer.measureLevels([{ fromUs: 0, toUs: 5_000_000 }]);
```

Peak and RMS per channel of each range (`{ fromUs, toUs, peak: [l, r], rms: [l, r] }`, linear), for meters and loudness checks without rendering the mix. A mono mix repeats its channel.

### `mixer.attachToPreview(player)`

```ts
function attachToPreview(player: VideoPreviewPlayer | null): Promise<AudioMixerStatus>;
```

```ts
await mixer.attachToPreview(preview);
```

Makes the mix the sound of a [video preview](videopreview.md) instead of the clip's own track: the preview's position is the mix position, and the mixer's own output stops. `null` gives the preview its track back. The preview's clip needs a playable audio track (`VIDEO_PREVIEW_AUDIO_UNSUPPORTED` otherwise). The preview ends when both its video and the mix have ended, so a mix longer than the clip plays on over the last frame (the preview's `durationUs` stays the clip's). A composition preview (segments, blanks) takes its sound through `composition.audio` instead ([videopreview.md](videopreview.md#composition)): there the mix is cut or padded to the picture's length and needs no audio track in the clip.

### `mixer.getStatus()`

```ts
function getStatus(): Promise<AudioMixerStatus>;
```

```ts
const { state, positionUs, underruns } = await mixer.getStatus();
```

The state and position of the live output plus readouts for a debug overlay. Fields: [`AudioMixerStatus`](#audiomixerstatus).

### `mixer.destroy()`

```ts
function destroy(): Promise<void>;
```

```ts
await mixer.destroy();
```

Stops the output, detaches a preview and frees the mixer and its sources. Calling it twice is harmless; other calls afterwards reject with `AUDIO_MIX_NOT_FOUND`.

---

## Mix plan

**`MixPlan`**

| Field | Default | Meaning |
| --- | --- | --- |
| `clips` | required | `MixClip[]`, see below. |
| `ducking` | — | `MixDucking[]`. |
| `crossfades` | — | `MixCrossfade[]`. |
| `channels` | `2` | `1` or `2`. Fixed for a mixer. |
| `sampleRate` | `48000` | Mix rate, 8000–192000. Fixed for a mixer. |
| `durationUs` | end of the last clip | Length of the mix. |

**`MixClip`**

| Field | Default | Meaning |
| --- | --- | --- |
| `id` | required | Unique in the plan; ducking and crossfades refer to it. |
| `source` | required | `{ file: FileSource }`, `{ buffer: OfflineAudioBufferIdSource }` (mono or stereo) or `{ video: OfflineVideoBufferIdSource, track?: 0 }`. |
| `sourceInUs` / `sourceOutUs` | `0` / source end | The part of the source the clip plays. Past the end of the source is silence. |
| `startUs` | required | Where the clip starts on the mix timeline. |
| `gain` | `1` | Linear, 0–16. |
| `fadeIn` / `fadeOut` | — | `{ durationUs, curve? }` (`MixFade`). |
| `gainPoints` | — | `[{ timeUs, gain }]`, clip-local, in time order; linear between points, the first and last values hold. |
| `muteRanges` | — | `[{ fromUs, toUs }]`, clip-local: silent inside, with a 5 ms linear ramp outside each edge. |
| `pan` | `0` | −1 (left) … 1 (right), see [Pan and channels](#pan-and-channels). |
| `speed`, `keepPitch` | `1`, `true` | `speed` 0.25–4; see [Speed and pitch](#speed-and-pitch). |

**Fade curves** (`MixFadeCurve`, `t` from 0 = silent to 1 = full): `linear` `t`; `equalPower` `sin(t·π/2)`; `sCurve` `t²(3 − 2t)`; `exponential` linear in dB from −60 dB to 0 dB (exactly 0 at `t = 0`). A fade-out is the mirror of the fade-in.

**`MixDucking`**: `{ targets, triggers, amountDb = −12, attackUs = 50000, releaseUs = 300000 }` (µs, each 0–60 s). While any trigger clip plays (its range on the timeline), the targets go down by `amountDb`, moving linearly in dB: the full amount takes `attackUs`, the way back `releaseUs`. A new trigger during the release starts from where the gain is. A clip cannot duck itself.

**`MixCrossfade`**: `{ from, to, durationUs, curve = 'equalPower' }` at the seam where `from` ends and `to` starts (they must meet, else `AUDIO_MIX_INVALID_PLAN`). The crossfade is centred on the seam and uses the source material past `from`'s out and before `to`'s in. Where there is less material on one side it moves to the other side, and it is shortened to what both sides have; `mixer.info.crossfades` gives the range as applied. `equalPower` keeps the power constant (for unrelated material); `linear` keeps the gain constant (for the same material on both sides).

There is no limiter: a mix above full scale is not clipped in a rendered buffer (players and encoders clip it).

## Pan and channels

| Clip | Mix | Result |
| --- | --- | --- |
| mono | stereo | −3 dB pan law: angle `(pan + 1)·π/4`, left `cos`, right `sin`. Centred, each channel is at −3 dB (the power is kept). |
| stereo | stereo | Balance: `pan < 0` lowers the right channel, `pan > 0` the left. Centred, the clip is unchanged. |
| mono | mono | Unchanged (pan ignored). |
| stereo | mono | The two channels averaged. |

## Speed and pitch

A clip with `speed` `s` covers `(sourceOutUs − sourceInUs) / s` of the timeline: it begins at `startUs` and ends sample-exact where that length says (a 4 s range at 0.5× is 8 s, at 2× 2 s). Fades, `gainPoints`, `muteRanges`, ducking and crossfades are all on the timeline, so they do not move with the speed. A crossfade handle of `d` on the timeline is `d · s` of source. Nothing is shifted: the audio at timeline position `t` is the source around `sourceInUs + t · s`, also after a seek.

- `keepPitch: true` (default): time-stretch. The pitch stays; speech and music hold up well between 0.5× and 2×; further out the sound smears more and transients lose their edge.
- `keepPitch: false`: the clip is resampled, so the pitch moves with the speed (2× = one octave up, 0.5× = one octave down).

A changed speed is paid for when the plan is prepared (`createAudioMixer`, `updatePlan`, the export), and that cost grows with the clip's length; playing and rendering a changed-speed clip costs the same as any other clip. `updatePlan` prepares again only the clips whose `speed`, `keepPitch` or range changed; during playback the change takes effect when the new plan is ready.

## Playback semantics

- The live output opens with the first `play()`. Before it, `seekTo` and `setVolume` reject with `AUDIO_MIX_OUTPUT_FAILED`; `pause` resolves and changes nothing.
- `state` is `idle` until the output opens, then `playing`, `paused` or `ended`. `play()` after the end starts over.
- `play()` while playing and `pause()` while not playing change nothing (no restart, the position stays).
- iOS without the `audio` background mode suspends the app in the background: a playing live output holds there and plays on from where it held when the app is back. When the system flushed the output (a route or output change), it is fed again from the position.
- A new plan reaches a playing mix without a restart and crossfaded over 10 ms.
- `underruns` counts the times the output ran dry while playing (the mix was late); `aheadMs` is the audio queued ahead of the playhead.
- While the mixer is the sound of a preview, the preview's controls drive it; the mixer's own `play` / `pause` / `seekTo` / `setVolume` reject with `AUDIO_MIX_OUTPUT_FAILED`.

## Sound of an export

`exportVideo(video, output, format, { audio: { mix } })` takes a `MixPlan` (a mixer is made for the export and destroyed after it) or an `AudioMixer` (used as it is, with its plan at the time of the call). Time 0 of the mix is time 0 of the output; the mix is cut or padded with silence to the output length. The file's audio has the mix's channels. See [videobuffer-offline.md](videobuffer-offline.md).

---

## JS Events

The mixer sends no JS events. Read the live output's position and readouts with [`getStatus()`](#mixergetstatus).

## Error codes

- Import `AudioMixErrorCode` as a type from `react-native-sherpa-onnx/audiomix` for the corresponding code strings.

| Code | When |
| --- | --- |
| `AUDIO_MIX_INVALID_PLAN` | Malformed plan: unknown or duplicate ids, bad ranges, gains or pan out of range, crossfade clips that do not meet, a changed rate or channel count in `updatePlan`, a `speed` outside 0.25–4; also a volume outside 0–1. |
| `AUDIO_MIX_SOURCE_FAILED` | A source cannot be read: missing or undecodable file, a buffer that is not mono or stereo, a video without a decodable audio track. |
| `AUDIO_MIX_NOT_FOUND` | The mixer was destroyed. |
| `AUDIO_MIX_OUTPUT_FAILED` | The audio output cannot be opened, the mixer plays in a preview (use the preview's controls), or `seekTo` / `setVolume` before the first `play()`. |
| `VIDEO_PREVIEW_AUDIO_UNSUPPORTED` | `attachToPreview` on a preview whose clip has no playable audio track. |
| `VIDEO_SPOOL_IO` | A spool file (decoded file or video range, a changed-speed clip, a render to a buffer) cannot be written or mapped: the cache folder is full or not writable. |
| `VIDEO_CANCELLED` | The export the mix is part of was cancelled while its sound was prepared. |
| `VIDEO_…` codes of the audio extract | A video source whose track cannot be read (see [videobuffer-offline.md](videobuffer-offline.md#error-codes)). |

## Types and constants

```ts
import { createAudioMixer } from 'react-native-sherpa-onnx/audiomix';

import type {
  MixPlan, // clips, ducking, crossfades, channels, sampleRate, durationUs
  MixClip, // one source range placed on the timeline
  MixClipSource, // { file } | { buffer } | { video, track? }
  MixFade, // { durationUs, curve? }
  MixFadeCurve, // 'linear' | 'equalPower' | 'sCurve' | 'exponential'
  MixGainPoint, // { timeUs, gain } (clip-local)
  MixMuteRange, // { fromUs, toUs } (clip-local)
  MixDucking, // { targets, triggers, amountDb?, attackUs?, releaseUs? }
  MixCrossfade, // { from, to, durationUs, curve? }
  MixCrossfadeInfo, // { from, to, startUs, endUs } as applied
  AudioMixer, // the mixer: updatePlan, play, pause, seekTo, setVolume, render…, getStatus, destroy
  AudioMixerInfo, // { mixerId, sampleRate, channels, durationUs, crossfades }
  AudioMixerStatus, // getStatus() result, see below
  MixLevels, // { fromUs, toUs, peak, rms } per range
} from 'react-native-sherpa-onnx/audiomix';
```

### `AudioMixerStatus`

| Field | Meaning |
| --- | --- |
| `state` | `idle` (no output opened), `paused`, `playing`, `ended`. |
| `positionUs`, `durationUs`, `sampleRate`, `channels`, `clips` | Position and plan of the live output. |
| `underruns` | Times the output ran dry while playing (the mix was late). |
| `outputUnderruns` | The platform's own count (Android `AudioTrack`); `-1` where the platform does not report one. |
| `aheadMs` | Audio queued ahead of the playhead. |
| `renderMsMean` / `renderMsMax` | Time to mix one 10 ms block. |
| `planSwaps` | Plans the playhead has taken (the first included). |
| `ramBytes` / `mappedBytes` | Native memory of the sources: RAM, and memory-mapped spool files (decoded files and video ranges, large resampled or changed-speed clips). A buffer read in place is not counted. |
| `previewPlayerId` | The preview player the mixer is the sound of, if any. |

## See also

- [videobuffer-offline.md](videobuffer-offline.md): `exportVideo` and its `audio` option.
- [videopreview.md](videopreview.md): the preview a mixer can be the sound of.
- [audio-conversion.md](audio-conversion.md): `saveAudioAsFile`, used by `renderToFile`.
- [audiobuffer-offline.md](audiobuffer-offline.md): offline AudioBuffers as sources and render targets.
- [audiopeaks.md](audiopeaks.md): waveform peaks of a rendered mix.

## Use case examples

<details>
<summary>Voice-over on a video with the music ducked under the voice</summary>

```ts
const mixer = await createAudioMixer({
  clips: [
    { id: 'clip', source: { video }, startUs: 0 },
    { id: 'music', source: { file: musicFile }, startUs: 0, gain: 0.6,
      fadeOut: { durationUs: 2_000_000, curve: 'sCurve' } },
    { id: 'voice', source: { buffer: voiceOver }, startUs: 3_000_000 },
  ],
  ducking: [{ targets: ['music', 'clip'], triggers: ['voice'], amountDb: -15 }],
});
await exportVideo(video, { kind: 'fs', path: '/tmp/voiceover.mp4' }, 'mp4', { audio: { mix: mixer } });
await mixer.destroy();
```

</details>

<details>
<summary>Crossfade between two takes and preview it with the picture</summary>

```ts
const mixer = await createAudioMixer({
  clips: [
    { id: 'take1', source: { buffer: take1 }, startUs: 0, sourceOutUs: 8_000_000 },
    { id: 'take2', source: { buffer: take2 }, startUs: 8_000_000, sourceInUs: 2_000_000 },
  ],
  crossfades: [{ from: 'take1', to: 'take2', durationUs: 400_000, curve: 'linear' }],
});
await mixer.attachToPreview(preview); // the preview's play / seek now drive the mix
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
