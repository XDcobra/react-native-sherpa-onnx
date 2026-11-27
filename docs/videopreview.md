# Video preview (`react-native-sherpa-onnx/videopreview`)

| | ![Video preview player](./images/videobuffer-videopreview.png) | |
| --- | --- | --- |

Preview a `VideoBuffer` (offline or live) with play, pause, seek, frame step, and optional synced audio.

Import from `react-native-sherpa-onnx/videopreview`. The player object is independent of the view: create it first, then attach `<VideoPreviewView player={player} />`.

## Create

```ts
import {
  createVideoPreviewPlayer,
  VideoPreviewView,
} from 'react-native-sherpa-onnx/videopreview';

const player = await createVideoPreviewPlayer(video, {
  audio: { source: 'track' }, // default; use { source: 'none' } for silent video
  onAudioUnavailable: (e) => {
    if (e.reason === 'unsupportedCodec') {
      // show a hint — video keeps playing
    }
  },
});
```

`player.initialSnapshot.audio` already reflects create-time audio (absent / unsupported / playing). Playback rate is `1.0` in v1. Reverse playback is not supported; seek backwards instead.

## Controls

| UI | API |
|---|---|
| Play / resume / restart after ended | `player.play()` |
| Pause | `player.pause()` |
| Seek | `player.seekTo(ms)` / `player.seekBy(deltaMs)` |
| Scrub | `seekTo(ms, { mode: 'closestKeyframe' })` while dragging, `seekTo(ms)` on release |
| Frame step | `player.stepFrame(1)` / `player.stepFrame(-1)` (playing pauses) |
| Live edge | `player.seekToLiveEdge()` |

## Audio unavailable

When the buffer has no track, an unsupported codec (for example AC-3), or decode/output fails, **video continues**. You get:

1. `initialSnapshot.audio.status === 'unavailable'`
2. `options.onAudioUnavailable` (registered before native create)
3. `player.addListener('audioUnavailable', …)`

Strict mode: `audio: { source: 'track', required: true }` rejects create instead.

When the decoder cannot open the track (`decodeFailed`) or the sound output fails while the preview runs (`outputFailed`), `audioUnavailable` fires and from then on the snapshot's `audio` is `{ status: 'unavailable', reason, code, codec }`. The preview keeps its play state: a paused preview stays where it is, a playing one plays on without sound from where the sound stopped. With `required: true` it goes to `error` instead.

## View

| | ![Video preview player](./images/videobuffer-videopreview.png) | |
| --- | --- | --- |

```tsx
<VideoPreviewView
  player={player}
  resizeMode="contain"
  androidViewType="surfaceView"
/>
```

`androidViewType: 'textureView'` is for overlays, animations, and rounded corners. iOS ignores it.

## Export audio into AudioBuffer

Use `createOfflineAudioBufferFromVideo` / `createLiveAudioBufferFromLiveVideo` from `react-native-sherpa-onnx/videobuffer` for STT and other pipeline features ([offline](videobuffer-offline.md), [live](videobuffer-streaming.md)). Preview does not play through an AudioBuffer.

## API reference

### `createVideoPreviewPlayer(source, options?)`

```ts
export function createVideoPreviewPlayer(
  source: PipelineVideoBufferIdSource,
  options?: VideoPreviewPlayerOptions
): Promise<VideoPreviewPlayer>;
```

```ts
const player = await createVideoPreviewPlayer(video, { audio: { source: 'track' } });
```

Opens a preview session on an offline or live `VideoBuffer`. Returns a `VideoPreviewPlayer`; `initialSnapshot` already has the start position, seekable range, and audio status. Default audio is the clip track (video continues if audio is missing). `required: true` rejects create instead. Pass `decodePolicy` to override the display decoder.

| Option | Default | Meaning |
| --- | --- | --- |
| `startAtMs` | `0` | Where an offline clip (or a finished live buffer) starts, clamped to the clip. The first frame shown is the one nearest to it. |
| `live.startAt` | `'liveEdge'` | Recording live buffer: `'liveEdge'` starts at the edge minus `targetLatencyMs` and follows it; `'oldest'` starts at the oldest frame kept. |
| `live.targetLatencyMs` | `1000` | How far behind the edge a following preview plays. |
| `live.maxLatencyMs` | `targetLatencyMs + 2000` | Lag behind the edge at which a following preview jumps back (`liveEdgeResync`). Must be above `targetLatencyMs`. |
| `volume` | `1` | Linear gain `0…1` of the preview's sound. |
| `muted` / `loop` / `pauseOnBackground` | `false` / `false` / `true` | As the setters below. |
| `progressIntervalMs` | `250` | `progress` event interval, `50…5000`. |

**Live buffers.** A preview that starts at the edge, or after `seekToLiveEdge()`, follows it (`atLiveEdge: true`). If it falls more than `maxLatencyMs` behind (a slow decode, a burst of packets from the producer), it seeks to the edge minus `targetLatencyMs`, plays on and emits `liveEdgeResync`. A pause or a seek elsewhere stops following; play then goes on from there. When the buffer finishes, `durationMs` is known and the end of the buffer ends playback.

When the clock of a playing preview reaches the newest frame of a recording buffer, it does not run past it: the state becomes `buffering` (the last frame stays, the sound pauses, the position holds at the edge) and goes back to `playing` once about 300 ms more arrived or the buffer finished. A pause while buffering pauses at once.

A bounded live buffer (`retention: 'none'`, or a `maxSeconds` spool) drops its oldest frames. When it drops the data under the playhead (a paused preview, one that started at `'oldest'`, or one that fell behind), the preview moves to the oldest keyframe the buffer still holds and emits `positionEvicted { previousMs, newMs }`; a playing preview keeps playing, a paused one stays paused. `seekableRange` is what the ring and the spool still hold.

**Times.** Every time in the snapshot, the events and the seek results is in milliseconds with the microseconds kept (`1533.333` for frame 46 at 30 fps), the same on Android and iOS. Seek targets may have fractions too.

### `useVideoPreviewPlayer(source, options?)`

```ts
export function useVideoPreviewPlayer(
  source: PipelineVideoBufferIdSource | null,
  options?: VideoPreviewPlayerOptions
): VideoPreviewPlayer | null;
```

```ts
const player = useVideoPreviewPlayer(video, { loop: true });
```

Creates the player when `source` is set and `destroy()`s it on unmount or when the buffer id changes. `null` source yields `null`. Create failures go to `options.onError`.

### `useVideoPreviewStatus(player, options?)`

```ts
export function useVideoPreviewStatus(
  player: VideoPreviewPlayer | null,
  options?: { smoothPosition?: boolean }
): VideoPreviewSnapshot | null;
```

```ts
const snap = useVideoPreviewStatus(player);
```

React snapshot for UI: `state`, `positionMs`, `durationMs`, `seekableRange`, `liveEdgeMs`, `audio`. Subscribes to `stateChanged` / `progress` / seek / `ended`. `stats` (frames shown / dropped, sound underruns, A/V offset), `audio` and `videoAttached` are refetched from the native snapshot on state changes, seeks, first frame and progress ticks (at most about 4 reads per second), so they stay current while playing and right after a view attaches.

`smoothPosition: true` moves `positionMs` on every animation frame while `playing`: the last reported position plus the time since it was true (the progress event's `nativeTimestampMs`), up to the end of the clip or the live edge and at most one second past the last report. While a recording buffer grows (its edge moved on since the previous progress event), the edge moves on in real time from its last report as well, so a preview close behind it glides instead of stopping at the reported edge until the next event. A producer in real time adds one frame per frame interval, so that edge is at most one frame ahead of the real one; when the producer stops, the preview holds at its newest frame and reports `buffering`. The frames read nothing from native. Paused, seeking, buffering and ended show the reported position.

### `useVideoPreviewProgress(player)`

```ts
export function useVideoPreviewProgress(
  player: VideoPreviewPlayer | null
): { positionMs: number; durationMs: number | null };
```

```ts
const { positionMs, durationMs } = useVideoPreviewProgress(player);
```

Thin wrapper over `useVideoPreviewStatus` for a scrubber: current position and clip duration (`null` while live duration is unknown).

### `VideoPreviewView`

```ts
export function VideoPreviewView(props: VideoPreviewViewProps): JSX.Element;
```

```tsx
<VideoPreviewView player={player} resizeMode="contain" />
```

Native surface bound to `player`. `resizeMode` is `contain` | `cover` | `stretch`. Android `androidViewType` is `surfaceView` (default) or `textureView` (overlays / rounded corners); iOS ignores it. `player={null}` renders an empty `View`.

A view can attach to a live buffer before its producer delivered anything: the decoder is chosen and configured when the buffer gets its codec config (with the first packets), and the first frame then shows without an error. Until then `videoAttached` is `false`.

### `player.play()`

```ts
play(): Promise<void>;
```

```ts
await player.play();
```

Starts or resumes playback. After `ended`, restarts from the beginning (or loops when `setLoop(true)`). Calling it while the preview already plays resolves without an error and changes nothing. It rejects only before the preview is ready, after it failed, and after `destroy()`.

### `player.pause()`

```ts
pause(): Promise<void>;
```

```ts
await player.pause();
```

Pauses at the current position. Calling it while the preview is not playing (ready, paused or ended) resolves without an error and changes nothing. It rejects after `destroy()` with `VIDEO_PREVIEW_RELEASED`, and on a failed preview.

### `player.seekTo(positionMs, options?)`

```ts
seekTo(
  positionMs: number,
  options?: { mode?: VideoPreviewSeekMode }
): Promise<VideoPreviewSeekResult>;
```

```ts
await player.seekTo(1500, { mode: 'closestKeyframe' });
```

Seeks to `positionMs`. Modes: `exact` (default), `keyframe`, `closestKeyframe` (use while scrubbing; `exact` on release). Resolves when the frame is shown: `completed`, or `clamped` when the target was outside the seekable window (it went to the nearest end). A seek command made before the frame is shown replaces it: the first one resolves `superseded` (its `actualMs` is where the newer one goes). `requestedMs` is the position asked for, `actualMs` the frame shown (an exact seek shows the frame nearest to the target, on every platform and display decoder, also in a stream with B-frames whose frames are decoded in another order than they are shown). A `destroy()` while the seek runs rejects it with `VIDEO_PREVIEW_RELEASED`. A seek always settles: if the decoder loses the frame an exact seek lands on, the nearest frame it still shows is the result (on iOS the software display decoder reports it after 16 later frames or 250 ms), and if it shows no frame at all, the seek settles one second after the whole stream was fed, `actualMs` being the target.

### `player.seekBy(deltaMs, options?)`

```ts
seekBy(
  deltaMs: number,
  options?: { mode?: VideoPreviewSeekMode }
): Promise<VideoPreviewSeekResult>;
```

```ts
await player.seekBy(-2000);
```

Relative seek from the current position (negative is backward). Same modes as `seekTo`; the result's `requestedMs` is the target (current position plus `deltaMs`), `actualMs` where it went.

### `player.seekToLiveEdge()`

```ts
seekToLiveEdge(): Promise<VideoPreviewSeekResult>;
```

```ts
await player.seekToLiveEdge();
```

Jumps to the live edge minus `live.targetLatencyMs` and follows the edge again. The result's `requestedMs` is the edge, `actualMs` the position it went to. Offline clips reject with `VIDEO_PREVIEW_INVALID_STATE`.

### `player.stepFrame(direction)`

```ts
stepFrame(direction: 1 | -1): Promise<VideoPreviewSeekResult>;
```

```ts
await player.stepFrame(1);
```

Steps one decoded frame forward (`1`) or back (`-1`). Pauses if playing. `direction` must be `1` or `-1`. Resolves when the frame is shown (or `superseded` by a newer seek command); `requestedMs` and `actualMs` of the result are that frame's time (the current one at either end of the clip).

### `player.setVolume(volume)`

```ts
setVolume(volume: number): Promise<void>;
```

```ts
await player.setVolume(0.5);
```

Linear gain `0…1` on preview audio. Does not change `muted`.

### `player.setMuted(muted)`

```ts
setMuted(muted: boolean): Promise<void>;
```

```ts
await player.setMuted(true);
```

Mutes or unmutes preview audio. Video keeps playing.

### `player.setLoop(loop)`

```ts
setLoop(loop: boolean): Promise<void>;
```

```ts
await player.setLoop(true);
```

When `true`, reaching EOS seeks to start and plays again instead of emitting `ended`. If already `ended`, starts a replay immediately.

### `player.getSnapshot()`

```ts
getSnapshot(): Promise<VideoPreviewSnapshot>;
```

```ts
const snap = await player.getSnapshot();
```

Fresh native snapshot (state, position, audio, stats). Prefer `useVideoPreviewStatus` in React; use this for a one-shot read.

`stats`: `framesRendered` frames shown, `framesDropped` frames that missed their time (Android: released too late; iOS: handed to the display more than a frame after their time), `audioUnderruns` how often the sound output ran dry while playing (Android: the AudioTrack's own count; iOS: the output played everything written before the sound's end and nothing new came for 50 ms), `avOffsetMs` how far the picture runs behind (negative) or ahead of the clock, averaged.

### `player.addListener(type, listener)`

```ts
addListener<T extends VideoPreviewEventType>(
  type: T,
  listener: (e: VideoPreviewEventOf<T>) => void
): () => void;
```

```ts
const off = player.addListener('progress', (e) => console.log(e.positionMs));
```

Subscribes to one event type. Returns an unsubscribe. Create-time `onAudioUnavailable` / `onError` avoid a listener race; see [JS Events](#js-events).

### `player.destroy()`

```ts
destroy(): Promise<void>;
```

```ts
await player.destroy();
```

Destroys the native session and frees the display decoder slot. Idempotent. Destroy the player before `releaseVideoBuffer`.

## JS Events

Native channel `SherpaOnnxVideoPreviewEvent`. Subscribe with `player.addListener(type, handler)` (returns an unsubscribe). `useVideoPreviewStatus(player)` already listens for UI state.

Create-time (no listener race): `onAudioUnavailable`, `onError` on `createVideoPreviewPlayer`.

| `type` | When | Notes |
| --- | --- | --- |
| `stateChanged` | idle → preparing → ready / playing / paused / seeking / buffering / ended / error / released | `state`, `previousState`, `positionMs`. `buffering`: a recording live buffer has no newer frame yet (see [Live buffers](#createvideopreviewplayersource-options)) |
| `progress` | while playing (interval `progressIntervalMs`, default 250) | `positionMs`, `seekableRange`, `liveEdgeMs` |
| `firstFrameRendered` | first decoded frame after create or seek | `positionMs` |
| `seekCompleted` | seek finished (its frame is shown) | `result` (`status` `completed` / `clamped`, `requestedMs` as asked, `actualMs` the frame shown), `mode` |
| `seekClamped` | request was clamped to the seekable window | `requestedMs`, `actualMs`, `reason` |
| `positionEvicted` | a bounded live buffer dropped the data under the playhead | `previousMs` (where it was), `newMs` (the oldest keyframe kept); play state kept |
| `liveEdgeResync` | a preview following a recording live buffer fell more than `live.maxLatencyMs` behind and jumped back | `lagMs` (how far behind), `newMs` (edge minus `targetLatencyMs`) |
| `audioUnavailable` | no track / unsupported codec / decode or output failed | video continues; also `onAudioUnavailable` |
| `audioInterrupted` | Android audio focus loss (`focusLoss`), iOS audio session interruption (`sessionInterruption`) | `reason`; the preview pauses and `snapshot.audio` is `interrupted` until the next `play()` |
| `ended` | playhead reached EOS and `loop` is off | with `loop: true` the player seeks to start instead |
| `error` | renderer / invalid state | `code`, `message`; also `onError` |

```ts
const off = player.addListener('progress', (e) => {
  console.log(e.positionMs, e.seekableRange);
});
const offEnded = player.addListener('ended', () => {
  /* show Restart; loop already handled natively when setLoop(true) */
});
// …
off();
offEnded();
```

Buffer ingest events (live ring) are on the videobuffer API: [videobuffer-streaming.md — JS Events](videobuffer-streaming.md#js-events).

## Decoder budget

Preview takes one **display** slot (`hwVideoDisplay`). OCR, image-from-video, and `exportVideo` take **decode** slots (`hwVideoDecode`). RAM class and both caps: [videobuffer-offline.md — Budgets](videobuffer-offline.md#budgets). Policies: [codecs.md](./codecs.md).

| Job | Slot | Default `max` | Override |
| --- | --- | --- | --- |
| Preview (`createVideoPreviewPlayer`) | `hwVideoDisplay` | `1` (every RAM class) | `configureCodecs({ budgets: { hwVideoDisplay } })` **1–4**, or `decodePolicy` on create |
| OCR / `createOfflineImageBufferFromVideo` / `exportVideo` decode | `hwVideoDecode` | `1` low/mid, `2` high / veryHigh | `configureCodecs({ budgets: { hwVideoDecode } })` **1–4** |

`getCodecInfo()` reports `ramClass` and slot `max` / `inUse`. Raising a slot does not raise the decoded-frame MiB cap.

| `decodePolicy` | Android | iOS |
| --- | --- | --- |
| `preferHardware` (default) | Platform HW, then platform SW | `SampleBufferVideoRenderer` when VT reports HW; else fall back |
| `hardware` | Display HW only | System `SampleBufferVideoRenderer` |
| `software` | Platform / bundled SW | `DecodedSampleBufferRenderer` (NV12 frames from the selected SW decoder) |

| Code | Means | What to do |
| --- | --- | --- |
| `VIDEO_PREVIEW_DECODER_BUSY` | A view attached while every display decoder the `decodePolicy` allows is taken (each slot `inUse === max`; with `preferHardware` the hardware display slot and the software decode slot) | The view stays empty (`videoAttached: false`) and takes a decoder by itself when one is released; `play()` rejects with this code until then. `destroy()` the other preview (or unmount its view), wait for `subscribeCodecEvents` `slotFreed`, or raise `hwVideoDisplay` (still 1–4). A preview without a mounted view needs no display slot and plays its sound. |
| `VIDEO_DECODER_UNAVAILABLE` | No usable display decoder for the policy | Do not retry the same `decodePolicy`. Default `preferHardware` already falls back. Strict `hardware` fails on SW-only devices. |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | Decoded-frame RAM cap (process-wide) | Release other clips / ImageBuffers. Preview itself is usually small; parallel export / `'all'` sampling is the usual trigger. |

## Error codes

Thrown / rejected as `VideoPreviewError` (`code` + message `VIDEO_…: …`, native reject code the same). Budget codes: [Decoder budget](#decoder-budget). Clip open / ingest: [videobuffer-offline.md — Error codes](videobuffer-offline.md#error-codes).

Missing or unsupported **audio** does not reject `create` / `play` unless `audio: { source: 'track', required: true }`. Those cases emit `audioUnavailable` (and `initialSnapshot.audio.status === 'unavailable'`) while video continues.

| Code | Typical cause |
| --- | --- |
| `VIDEO_PREVIEW_INVALID_ARGUMENT` | Bad options: non-finite `startAtMs` / seek / latency, `volume` outside `0…1`, `progressIntervalMs` outside `50…5000`, `maxLatencyMs <= targetLatencyMs`, `stepFrame` not `1` / `-1`. |
| `VIDEO_PREVIEW_NOT_FOUND` | Unknown `playerId` (already released, or never created). |
| `VIDEO_PREVIEW_RELEASED` | Any method after `destroy()` except another `destroy()` (idempotent). |
| `VIDEO_PREVIEW_INVALID_STATE` | Command not legal in the current state (e.g. `seekToLiveEdge` on offline, `stepFrame` while the controller rejects it). Also the JS fallback when native returns an untyped code. |
| `VIDEO_PREVIEW_DECODER_BUSY` | Every display decoder is taken while a view is attached: `play()` rejects, `videoAttached` stays `false`, and the view attaches by itself when a slot frees. Without a view the preview plays its sound. See [Decoder budget](#decoder-budget). |
| `VIDEO_PREVIEW_RENDER_FAILED` | Surface / layer / sample submit failed (Android `MediaCodec` surface, iOS `SampleBuffer` / pixel pool). |
| `VIDEO_PREVIEW_AUDIO_UNSUPPORTED` | `audio.required: true` at create and the track is absent, not decodable, or output cannot open. |
| `VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED` | AudioTrack / renderer cannot open or died. Default: video continues, `audioUnavailable` / `audioInterrupted`. With `required: true` this becomes `error`. |
| `VIDEO_NO_AUDIO_TRACK` | Clip has no audio. Event `audioUnavailable` `reason: 'absent'`; create reject only if `required: true`. |
| `VIDEO_AUDIO_CODEC_UNSUPPORTED` | Track codec not in the SDK FFmpeg build (e.g. AC-3). Event `reason: 'unsupportedCodec'`; create reject only if `required: true`. |
| `VIDEO_AUDIO_DECODE_FAILED` | Preview audio decode died. Event `reason: 'decodeFailed'`; video continues unless `required: true`. |
| `VIDEO_BUFFER_NOT_FOUND` | `createVideoPreviewPlayer` on a released or unknown `VideoBuffer`. |
| `VIDEO_BUFFER_INVALID_STATE` | Preview command against a live buffer in a state the controller rejects. |
| `VIDEO_DECODER_UNAVAILABLE` | No usable display decoder for the resolved `decodePolicy`. Do not retry the same policy. See [Decoder budget](#decoder-budget). |
| `VIDEO_SW_DECODER_DISABLED` | `software` / bundled SW requested but `ffmpeg-vsw` is not present. |
| `VIDEO_CODEC_UNSUPPORTED` | Video codec not H.264/HEVC/VP9, or the display path cannot build format extras (e.g. HEVC/AVC params on iOS). iOS has no VideoToolbox VP9 — display uses bundled `ffmpeg.vp9`. |
| `VIDEO_FRAME_EVICTED` | Live ring dropped the PTS under the playhead (`positionEvicted`). Raise `ringSeconds` or use `retention: 'session'`. |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | Process decoded-frame cap. Unusual for preview alone. See [Decoder budget](#decoder-budget). |
