# Audio mixer (`react-native-sherpa-onnx/audiomix`)

## Introduction

A native mixer for editors: several clips (audio files, AudioBuffers, the sound of a video) placed on one timeline, with per-clip gain, fades, automation, mutes and pan, ducking and crossfades. The same mix plays live (the plan can change while it plays), renders to an AudioBuffer or a file, and is the sound of `exportVideo` (`audio: { mix }`).

Native first: the sources and the mixed audio stay in native memory. JavaScript sends the plan and gets small values back (ids, lengths, levels, status).

## Concepts

- **Plan** (`MixPlan`): clips, ducking rules and crossfades, the mix rate and the channel count. A plan is a description; `createAudioMixer` prepares it natively.
- **Clip**: `[sourceInUs, sourceOutUs)` of a source, placed at `startUs` on the mix timeline. Clip times (gain points, mute ranges) are relative to the clip's start, so they move with the clip.
- **Mix timeline**: starts at 0; it ends at `durationUs`, or where the last clip ends.
- **Frames**: every time is put on the frame grid of the mix rate once (`round(µs · rate / 10⁶)`), so clips that meet in µs meet in frames, with no gap and no overlap.
- **Sources**: prepared once per mixer at the mix rate. An AudioBuffer at the mix rate is read in place; other rates go through the band-limited resampler (libswresample). A file is decoded with FFmpeg. A video's track is decoded only for the ranges the plan uses (a clip inside a range that is already decoded reuses it). Plans of one mixer share their sources.
- **Live output**: a render thread mixes 10 ms blocks up to 200 ms ahead of the playhead. A new plan is taken at the next block, without locks, and the old and the new mix are crossfaded over 10 ms, so a change never clicks and playback does not restart.

```mermaid
flowchart LR
  F[Audio files] --> S[Sources at the mix rate<br/>native memory]
  B[AudioBuffers] --> S
  V[Video tracks<br/>used ranges] --> S
  P[MixPlan from JS] --> C[Compiled plan<br/>frames, gains, envelopes]
  S --> C
  C --> L[Live output<br/>10 ms blocks ahead]
  C --> R[renderToBuffer / renderToFile]
  C --> X[exportVideo audio: mix]
  C --> PV[Video preview sound]
```

## Quick start

```ts
import { createAudioMixer } from 'react-native-sherpa-onnx/audiomix';

const mixer = await createAudioMixer({
  clips: [
    { id: 'music', source: { file: musicFile }, startUs: 0, gain: 0.8,
      fadeIn: { durationUs: 1_000_000, curve: 'equalPower' } },
    { id: 'voice', source: { buffer: voiceBuffer }, startUs: 2_000_000 },
    { id: 'clip', source: { video }, startUs: 10_000_000, sourceInUs: 4_000_000, sourceOutUs: 9_000_000 },
  ],
  ducking: [{ targets: ['music'], triggers: ['voice'], amountDb: -12 }],
});

await mixer.play();
// Later, while it plays: lower the music, no restart.
await mixer.updatePlan({ ...plan, clips: plan.clips.map((c) => c.id === 'music' ? { ...c, gain: 0.5 } : c) });

const levels = await mixer.measureLevels([{ fromUs: 2_000_000, toUs: 4_000_000 }]);
await mixer.renderToFile({ kind: 'app', base: 'cache', path: 'mix.wav' }, 'wav');
await exportVideo(video, { kind: 'fs', path: '/tmp/out.mp4' }, 'mp4', { audio: { mix: mixer } });
await mixer.release();
```

## API reference

### `createAudioMixer(plan)`

```ts
function createAudioMixer(plan: MixPlan): Promise<AudioMixer>;
```

Checks the plan, prepares its sources and returns a mixer. `mixer.info` has the length and the crossfades as applied.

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
| `fadeIn` / `fadeOut` | — | `{ durationUs, curve? }`. |
| `gainPoints` | — | `[{ timeUs, gain }]`, clip-local, in time order; linear between points, the first and last values hold. |
| `muteRanges` | — | `[{ fromUs, toUs }]`, clip-local: silent inside, with a 5 ms linear ramp outside each edge. |
| `pan` | `0` | −1 (left) … 1 (right), see **Pan and channels**. |
| `speed`, `keepPitch` | `1`, `true` | `speed` 0.25–4: the clip covers `(out − in) / speed` of the timeline. `keepPitch: true` time-stretches (the pitch stays); `false` resamples (the pitch follows the speed). See **Speed and pitch**. |

**Fade curves** (`t` from 0 = silent to 1 = full): `linear` `t`; `equalPower` `sin(t·π/2)`; `sCurve` `t²(3 − 2t)`; `exponential` linear in dB from −60 dB to 0 dB (exactly 0 at `t = 0`). A fade-out is the mirror of the fade-in.

**`MixDucking`**: `{ targets, triggers, amountDb = −12, attackMs = 50, releaseMs = 300 }`. While any trigger clip plays (its range on the timeline), the targets go down by `amountDb`, moving linearly in dB: the full amount takes `attackMs`, the way back `releaseMs`. A new trigger during the release starts from where the gain is. A clip cannot duck itself.

**`MixCrossfade`**: `{ from, to, durationUs, curve = 'equalPower' }` at the seam where `from` ends and `to` starts (they must meet, else `AUDIO_MIX_INVALID_PLAN`). The crossfade is centred on the seam and uses the source material past `from`'s out and before `to`'s in. Where there is less material on one side it moves to the other side, and it is shortened to what both sides have; `mixer.info.crossfades` gives the range as applied. `equalPower` keeps the power constant (`cos` / `sin`, for unrelated material); `linear` keeps the gain constant (for the same material on both sides).

**Pan and channels**

| Clip | Mix | Result |
| --- | --- | --- |
| mono | stereo | −3 dB pan law: angle `(pan + 1)·π/4`, left `cos`, right `sin`. Centred, each channel is at −3 dB (the power is kept). |
| stereo | stereo | Balance: `pan < 0` lowers the right channel, `pan > 0` the left. Centred, the clip is unchanged. |
| mono | mono | Unchanged (pan ignored). |
| stereo | mono | The two channels averaged. |

**Speed and pitch**

A clip with `speed` `s` covers `(sourceOutUs − sourceInUs) / s` of the timeline: at `startUs` it begins, and it ends sample-exact where that length says (a 4 s range at 0.5× is 8 s, at 2× 2 s). Fades, `gainPoints`, `muteRanges`, ducking and crossfades are all on the timeline, so they do not move with the speed. A crossfade handle of `d` on the timeline is `d · s` of source.

- `keepPitch: true` (default): time-stretch (signalsmith-stretch, MIT, vendored). The pitch stays; speech and music hold up well between 0.5× and 2×, further out the sound smears more and transients lose their edge.
- `keepPitch: false`: the clip is resampled with the band-limited resampler, so the pitch moves with the speed (2× = one octave up, 0.5× = one octave down).
- The stretch is computed once when the plan is prepared (`createAudioMixer`, `updatePlan`, the export), over the part of the source the clip plays, plus its crossfade handles and 150 ms of context at each edge so the clip starts warm. The result is native memory like any source (above 8 MB in a memory-mapped spool file: a stretch is written to it as it is produced; a `keepPitch: false` resample, like the resample of a buffer at another rate, is made in RAM first and then spooled, so it needs its full size in RAM once while the plan is prepared). The render itself is as cheap as an unstretched clip; its cost is in preparing the plan, which grows with the clip's length. A clip that stays unchanged in `updatePlan` is not stretched again; a changed `speed` / `keepPitch` / range of a clip stretches that clip again (a live change takes effect when the new plan is ready, crossfaded over 10 ms like any plan change).
- The stretcher's latency is compensated inside the stretch, so nothing is shifted: the audio at timeline position `t` is the source around `in + t · s`, also after a seek.

There is no limiter: a mix above full scale is not clipped in the buffer (players and encoders clip it).

### `AudioMixer`

| Member | Meaning |
| --- | --- |
| `mixerId`, `sampleRate`, `channels`, `info` | `info`: `{ durationUs, crossfades: [{ from, to, startUs, endUs }] }` of the plan in use. |
| `updatePlan(plan)` | Replaces the plan. Sources the plans share are kept; a playing mix takes it at the next block (crossfaded over 10 ms). `sampleRate` and `channels` cannot change (`AUDIO_MIX_INVALID_PLAN`). |
| `renderToBuffer({ fromUs?, toUs? })` | A new offline AudioBuffer of the range (interleaved when stereo). |
| `renderToFile(destination, format, options?)` | Renders, then encodes with `saveAudioAsFile` (wav, flac, mp3, m4a, …; `options` as there, plus `fromUs` / `toUs`). |
| `measureLevels(ranges)` | `[{ fromUs, toUs, peak: [l, r], rms: [l, r] }]`, linear, computed natively. A mono mix repeats its channel. |
| `play()` / `pause()` / `seekTo(us)` / `setVolume(0..1)` | The live output; the first `play` opens it. Play after the end starts over. |
| `getStatus()` | `AudioMixerStatus`, see below. |
| `attachToPreview(player \| null)` | The mix becomes the sound of a video preview instead of the clip's track (the preview's position is the mix position; the mixer's own output stops). `null` gives the preview its track back. The preview's clip needs a playable audio track (`VIDEO_PREVIEW_AUDIO_UNSUPPORTED` otherwise). The preview ends when both its video and the mix have ended, so a mix longer than the clip plays on over the last frame (the preview's `durationMs` stays the clip's). A composition preview (segments, blanks) takes its sound through `composition.audio` instead ([videopreview.md](./videopreview.md#composition)): the mix is cut or padded to the picture's length and needs no audio track in the clip. |
| `release()` | Stops the output, detaches a preview and frees the mixer and its sources. |

**`AudioMixerStatus`**

| Field | Meaning |
| --- | --- |
| `state` | `idle` (no output opened), `paused`, `playing`, `ended`. |
| `positionUs`, `durationUs`, `sampleRate`, `channels`, `clips` | |
| `underruns` | Times the output ran dry while playing (the mix was late). |
| `outputUnderruns` | The platform's own count (Android AudioTrack); `-1` where the platform does not report one. |
| `aheadMs` | Audio queued ahead of the playhead. |
| `renderMsMean` / `renderMsMax` | Time to mix one 10 ms block. |
| `planSwaps` | Plans the playhead has taken (the first included). |
| `ramBytes` / `mappedBytes` | Native memory of the sources: RAM (resampled buffers) and memory-mapped spool files (decoded files and video ranges, resampled buffers above 8 MiB). A buffer read in place is not counted. |
| `previewId` | The preview that plays the mixer, if any. |

### `exportVideo(…, { audio: { mix } })`

`mix` is a `MixPlan` (a mixer is made for the export and released after it) or an `AudioMixer` (used as it is, its plan at the time of the call). Time 0 of the mix is time 0 of the output; the mix is cut or padded with silence to the output length. The file's audio has the mix's channels. See [videobuffer-offline.md](./videobuffer-offline.md).

## Error codes

| Code | When |
| --- | --- |
| `AUDIO_MIX_INVALID_PLAN` | Malformed plan: unknown or duplicate ids, bad ranges, gains or pan out of range, crossfade clips that do not meet, a changed rate or channel count in `updatePlan`, a `speed` outside 0.25–4. |
| `AUDIO_MIX_SOURCE_FAILED` | A source cannot be read: missing or undecodable file, a buffer that is not mono or stereo, a video without a decodable audio track. |
| `AUDIO_MIX_NOT_FOUND` | The mixer was released. |
| `AUDIO_MIX_OUTPUT_FAILED` | The audio output cannot be opened, the mixer plays in a preview (use the preview's controls), or `seekTo` / `pause` / `setVolume` before the first `play()` (the output opens with it). |
| `VIDEO_PREVIEW_AUDIO_UNSUPPORTED` | `attachToPreview` on a preview without an audio output. |
| `VIDEO_SPOOL_IO` | A spool file (a decoded file or video range, a stretch, a render to a buffer) cannot be written or mapped: the cache folder is full or not writable. |
| `VIDEO_CANCELLED` | The export the mix is part of was cancelled while its sound was prepared. |
| `VIDEO_…` codes of the audio extractor | A video source whose track cannot be read (passed through from the video buffer, see [videobuffer-offline.md](./videobuffer-offline.md#error-codes)). |

## See also

- [videobuffer-offline.md](./videobuffer-offline.md): `exportVideo` and its `audio` option.
- [videopreview.md](./videopreview.md): the preview a mixer can play in.
- [audio-conversion.md](./audio-conversion.md): `saveAudioAsFile`, used by `renderToFile`.
- [audiobuffer-offline.md](./audiobuffer-offline.md): offline AudioBuffers as sources and render targets.
