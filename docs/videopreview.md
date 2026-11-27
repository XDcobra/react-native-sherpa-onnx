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

`player.initialStatus.audio` already reflects create-time audio (absent / unsupported / playing). Playback rate is `1.0` in v1. Reverse playback is not supported; seek backwards instead.

Times on the preview's timeline (positions, durations, seeks, ranges, event times) are microseconds (`…Us`), as in `exportVideo` and the mixer; wall-clock readouts (`progressIntervalMs`, `nativeTimestampMs`, latencies, A/V offsets, render times) are milliseconds (`…Ms`).

## Controls

| UI | API |
|---|---|
| Play / resume / restart after ended | `player.play()` |
| Pause | `player.pause()` |
| Seek | `player.seekTo(positionUs)` / `player.seekBy(deltaUs)` |
| Scrub | `seekTo(positionUs, { mode: 'closestKeyframe' })` while dragging, `seekTo(positionUs)` on release |
| Frame step | `player.stepFrame(1)` / `player.stepFrame(-1)` (playing pauses) |
| Live edge | `player.seekToLiveEdge()` |

## Audio unavailable

When the buffer has no track, an unsupported codec (for example AC-3), or decode/output fails, **video continues**. You get:

1. `initialStatus.audio.status === 'unavailable'`
2. `options.onAudioUnavailable` (registered before native create)
3. `player.addListener('audioUnavailable', …)`

Strict mode: `audio: { source: 'track', required: true }` rejects create instead.

When the decoder cannot open the track (`decodeFailed`) or the sound output fails while the preview runs (`outputFailed`), `audioUnavailable` fires and from then on the status's `audio` is `{ status: 'unavailable', reason, code, codec }`. The preview keeps its play state: a paused preview stays where it is, a playing one plays on without sound from where the sound stopped. With `required: true` it goes to `error` instead.

## Mixer as sound

`mixer.attachToPreview(player)` ([audiomix.md](./audiomix.md)) plays a mix instead of the clip's track: the preview's position is the mix position, play / pause / seek of the preview drive it, and plan updates apply while it plays. `attachToPreview(null)` gives the track back. The clip needs a playable audio track (`VIDEO_PREVIEW_AUDIO_UNSUPPORTED` otherwise). `status.stats.audioUnderruns` is the platform's underrun count of the preview's audio output (Android; 0 where the platform does not report one).

## Composition

`createVideoPreviewPlayer(video, { composition })` plays what an export of the same description makes: ranges of the clip and blanks, overlays and the sound, on the **output timeline**. Position, `durationUs`, seeks, `stepFrame`, `loop` and the end are all in output time, and the picture at time *t* is the frame `exportVideo` writes there (the same `Composition` scene builder draws both).

```ts
const player = await createVideoPreviewPlayer(video, {
  loop: true,
  composition: {
    segments: [
      { fromUs: 2_000_000, toUs: 4_000_000 },
      { blankUs: 500_000 },
      { fromUs: 0, toUs: 2_000_000 },
    ],
    overlays: [{ image, fromUs: 200_000, toUs: 1_400_000, x: 0.6, y: 0.05, w: 0.35, h: 0.2 }],
    audio: { mix: plan }, // a MixPlan, or an AudioMixer you made
  },
});
```

| Field | Meaning |
| --- | --- |
| `segments` | As `exportVideo`'s: ranges of the clip and blanks played back to back (any order, repeats allowed). Every entry lasts whole frames: the export's rule. Default: the whole clip. |
| `overlays` | As `exportVideo`'s: images over the picture, `fromUs` / `toUs` on the output timeline (also over blanks). |
| `layers`, `segments[].source` | As `exportVideo`'s (E24): videos and images over the segments, segments of other videos and still images. The files are opened as VideoBuffers for as long as the composition plays (until it is replaced or the player destroyed). Each video keeps a decoder for the whole composition: a preview shows at most `getMaxConcurrentVideoDecoders()` videos in all, else `setComposition` rejects with `VIDEO_DECODER_BUDGET_EXCEEDED`. `stats.renderer.decoders` lists every source's decoder with its tier. |
| `canvas`, `fit`, `crop` | As `exportVideo`'s (E23), per segment. Default: the player's own `canvas` / `fit` / `crop`. The view takes the composition's canvas. |
| `audio` | `{ source: 'track' }` (default): the clip's track cut like the picture, the export's sound (with E24 every segment's own file and the video layers at their `volume`). `{ source: 'none' }`: silent. `{ mix }`: a `MixPlan` (the player makes a mixer and destroys it with itself) or an `AudioMixer` you made; its time 0 is output time 0. The sound is cut or padded with silence to the length of the picture, so the audio clock runs to the end of the composition. |

`player.updateComposition(composition)` replaces it while the preview runs, without a restart:

- the same frames with other overlays only swap the scene;
- changed segments restart the **picture** at the same output time (a few frames late until it catches up with the clock) and never touch the sound;
- a mix plan goes into the player's own mixer with `updatePlan` (a swap at a block boundary, 10 ms crossfade), never through a flush.

`status.composition` carries `durationUs`, `frames`, `fps`, `pieces`, `overlays` and the kind of sound; `status.stats.sync` the A/V offset (below).

**Needs the compositor.** The legacy renderers draw a decoder's frames straight to a surface and cannot cut, blank or overlay, so a composition always runs on the compositor. The `renderer` option for a composition:

| Option | Result |
| --- | --- |
| `'auto'` (default), `'compositor'` | The compositor. `'auto'`'s other roads to the legacy renderer do not apply: the 1080p30 hardware cap, the upload-path hand-over after the decoder opened and the hand-over when the compositor fails. A failure is reported as an error (a decoder failure still gets its one software switch). |
| `'legacy'` | `VIDEO_PREVIEW_INVALID_ARGUMENT` at create. |
| No GPU platform on the device | `VIDEO_GPU_UNAVAILABLE`. |

A composition needs an **offline** buffer (a live one rejects with `VIDEO_PREVIEW_INVALID_ARGUMENT`) and must be set before a view is attached: pass it at create (or `updateComposition` on a player made with one).

**Seams.** A jump to another place in the clip (a non-contiguous seam) is a decoder seek: a hardware decoder needs a moment to restart from its keyframe, and the picture holds the last frame and then drops frames to catch up with the clock. The sound does not wait for it: the audio feed never runs on the decode thread, and the sound across a seam is sample for sample what the offline render of the same plan makes (a hard cut, as in the export). A seam that continues the clip (the next range starts where the last ended) is not a jump.

**A/V sync readout.** `stats.sync` is measured against the audio output's own timestamps (not against the clock the frames were scheduled from, which would read zero): for every frame handed to the display, the sound heard at its present time minus the frame's output time. Only frames shown while the sound plays are measured: not the first 1.5 s after a start or seek, and not the picture after the end of the sound (a clip whose picture runs on, where nothing plays to be in sync with).

| Field | Meaning |
| --- | --- |
| `offsetMs` / `windowMaxAbsMs` | Mean and largest |offset| of the last second (+ = the sound is ahead of the picture). |
| `meanMs` / `maxAbsMs` | The same over the whole run. |
| `driftMsPerMin` | Slope of the offset over the run (least squares over one mean per 5 s). |
| `frames` / `frameMs` | Frames measured, and the length of one frame. |

A composition's clock follows the audio output's timestamps, so this readout shows how closely the frames were scheduled to it (it does not check the output's timestamps themselves, and it uses the time a frame was asked to be presented at, not the display's actual one). A bias of a frame or less and a drift near zero mean the picture keeps to the sound the output reports.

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

## Renderer

The picture goes through one of two renderers, chosen with `renderer` at create:

| `renderer` | What draws the picture |
| --- | --- |
| `'compositor'` | The GPU compositor: the same picture `exportVideo` makes (rotation, mirror, the export's frame rule). Android draws into the view's surface with GLES, iOS into a `CAMetalLayer` with Metal. Frames are presented at the player's clock, on the display's vsync. |
| `'legacy'` | The renderers from before the compositor: Android decodes straight to the surface (or draws FFmpeg frames), iOS uses `AVSampleBufferDisplayLayer`. |
| `'auto'` (default) | The compositor where decoded frames reach the GPU without a copy: on iOS, and on Android for streams a hardware decoder takes into its SurfaceTexture or YUV target, up to 1080p at 30 fps (or the same pixel rate). The legacy renderer for streams only FFmpeg decodes on Android, above that rate, for recording live buffers, and whenever the compositor cannot start on the device's GPU. |

**Texts (E26).** `texts: VideoText[]` draws the same text and captions as `exportVideo({ texts })` over the picture, by the same native text engine and the same compositor path, so the preview shows what the export burns in (see [videobuffer-offline.md](./videobuffer-offline.md#export)). Times are on the timeline the preview plays: the clip's own (0 = its first frame), or with a `composition` its output timeline, as in the export. Only the compositor draws texts: `renderer: 'auto'` then means the compositor (also on streams `auto` would give to the legacy renderer), `'legacy'` is rejected with `VIDEO_PREVIEW_INVALID_ARGUMENT`. A `fontFile` must be `{ kind: 'fs', path }`. The texts are fixed at create.

**HDR and Log clips (E25).** Only the compositor tone maps, so `'auto'` keeps HDR (HLG, PQ, Dolby Vision 8.4) and Apple Log clips on it. By default (`dynamicRange: 'sdr'`) the preview shows the export's SDR picture of them. `dynamicRange: 'keepHdr'` shows them as HDR where the display and the surface can: on iOS 16+ with an EDR screen the `CAMetalLayer` takes BT.2100 HLG or PQ (the clip's own format) and the picture composes on a 10-bit canvas. Everywhere else it stays SDR; Android has no HDR preview surface yet. `stats.renderer.dynamicRange` (`'sdr'`, `'hlg'`, `'pq'`) and `dynamicRangeReason` say what the preview shows and why. LUTs and `colorOverride` of a composition's segments and layers show as in the export.

```ts
const player = await createVideoPreviewPlayer(hdrClip, { dynamicRange: 'keepHdr' });
const { stats } = await player.getStatus();
// stats.renderer ≈ { kind: 'compositor', dynamicRange: 'hlg', dynamicRangeReason: 'HDR display', … }
```

**Back from the background (iOS).** VideoToolbox may invalidate a decoder's session while the app is in the background. The compositor then opens the decoder again (the clip's and the composition's other videos) and the preview seeks to where it was (a `seekCompleted` event), so the picture goes on instead of freezing. It does so up to three times in a row; a fourth loss before a frame was shown is reported as `VIDEO_PREVIEW_RENDER_FAILED`.

`status.stats.renderer` reports what runs: `kind`, the frame rate over the last second, presented and dropped frames, the decoders and how their frames reach the GPU, and for the compositor the GPU time and render time per frame and the picture and view sizes.

```ts
const player = await createVideoPreviewPlayer(video, { renderer: 'compositor' });
const { stats } = await player.getStatus();
console.log(stats.renderer?.fps, stats.renderer?.gpuMsPerFrame, stats.renderer?.decoders);
```

**Canvas and picture size (E23).** `createVideoPreviewPlayer(video, { canvas, fit, crop })` shows the clip framed like `exportVideo` does with the same options (a canvas with a blur or colour background, `fit: 'fill' | 'fit'`, a `crop`), by the same scene code, so `captureFrame({ compareTo })` against the export's frame is exact. A framed preview needs the compositor: `'auto'` resolves to it, `renderer: 'legacy'` is rejected (`VIDEO_PREVIEW_INVALID_ARGUMENT`). The view lays itself out at the aspect of the picture it shows: the canvas, or the clip's upright size (rotation applied) without one; this replaces the fixed 16:9 the Android view assumed. `status.videoSize` has that size (`null` while unknown, a live buffer before its first frame), and `onVideoSizeChanged` at create (also the event `videoSizeChanged`) reports it right after the player is created and again when it changes.

```ts
const player = await createVideoPreviewPlayer(video, {
  renderer: 'compositor',
  canvas: { width: 1080, height: 1350, background: { blur: { radius: 0.03 } } },
  fit: 'fit',
  onVideoSizeChanged: ({ width, height }) => setAspect(width / height),
});
```

`player.captureFrame()` reads back what the compositor presented last, at the export's size, into an offline image buffer. With `compareTo` it measures the difference to another image natively, for example the export's frame at the same time:

```ts
await player.seekTo(1_200_000, { mode: 'exact' });
const still = await renderVideoThumbnails(video, [1_200_000], { maxSide: 0 });
const cap = await player.captureFrame({ compareTo: still.image });
// cap.sourceFrameIndex === still.frames[0].sourceFrameIndex; cap.difference.psnrDb
```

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

Opens a preview session on an offline or live `VideoBuffer`. Returns a `VideoPreviewPlayer`; `initialStatus` already has the start position, seekable range, and audio status. Default audio is the clip track (video continues if audio is missing). `required: true` rejects create instead. Pass `decodePolicy` to override the display decoder, `renderer` to pick the renderer ([Renderer](#renderer)), `canvas` / `fit` / `crop` to frame the picture like an export and `onVideoSizeChanged` to follow its size, `dynamicRange: 'keepHdr'` to show an HDR clip as HDR on an HDR display ([Renderer](#renderer)), `composition` to play segments, blanks, overlays and a mix ([Composition](#composition)).

| Option | Default | Meaning |
| --- | --- | --- |
| `startAtUs` | `0` | Where an offline clip (or a finished live buffer) starts, µs, clamped to the clip. The first frame shown is the one nearest to it. |
| `live.startAt` | `'liveEdge'` | Recording live buffer: `'liveEdge'` starts at the edge minus `targetLatencyMs` and follows it; `'oldest'` starts at the oldest frame kept. |
| `live.targetLatencyMs` | `1000` | How far behind the edge a following preview plays. |
| `live.maxLatencyMs` | `targetLatencyMs + 2000` | Lag behind the edge at which a following preview jumps back (`liveEdgeResynced`). Must be above `targetLatencyMs`. |
| `volume` | `1` | Linear gain `0…1` of the preview's sound. |
| `muted` / `loop` / `pauseOnBackground` | `false` / `false` / `true` | As the setters below. |
| `progressIntervalMs` | `250` | `progress` event interval, `50…5000`. |

**Live buffers.** A preview that starts at the edge, or after `seekToLiveEdge()`, follows it (`atLiveEdge: true`). If it falls more than `maxLatencyMs` behind (a slow decode, a burst of packets from the producer), it seeks to the edge minus `targetLatencyMs`, plays on and emits `liveEdgeResynced`. A pause or a seek elsewhere stops following; play then goes on from there. When the buffer finishes, `durationUs` is known and the end of the buffer ends playback.

When the clock of a playing preview reaches the newest frame of a recording buffer, it does not run past it: the state becomes `buffering` (the last frame stays, the sound pauses, the position holds at the edge) and goes back to `playing` once about 300 ms more arrived or the buffer finished. A pause while buffering pauses at once.

A bounded live buffer (`retention: 'none'`, or a `maxDuration` spool) drops its oldest frames. When it drops the data under the playhead (a paused preview, one that started at `'oldest'`, or one that fell behind), the preview moves to the oldest keyframe the buffer still holds and emits `positionEvicted { previousUs, newUs }`; a playing preview keeps playing, a paused one stays paused. `seekableRange` is what the ring and the spool still hold.

**Times.** Every timeline value in the status, the events and the seek results is in microseconds (`1533333` for frame 46 at 30 fps), the same on Android and iOS. Wall-clock values (`nativeTimestampMs`) and lag readouts (`lagMs`, the latencies) are milliseconds.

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
): VideoPreviewStatus | null;
```

```ts
const snap = useVideoPreviewStatus(player);
```

React status for UI: `state`, `positionUs`, `durationUs`, `seekableRange`, `liveEdgeUs`, `audio`. Subscribes to `stateChanged` / `progress` / seek / `ended`. `stats` (frames shown / dropped, sound underruns, A/V offset), `audio` and `videoAttached` are refetched from the native status on state changes, seeks, first frame and progress ticks (at most about 4 reads per second), so they stay current while playing and right after a view attaches.

`smoothPosition: true` moves `positionUs` on every animation frame while `playing`: the last reported position plus the time since it was true (the progress event's `nativeTimestampMs`), up to the end of the clip or the live edge and at most one second past the last report. While a recording buffer grows (its edge moved on since the previous progress event), the edge moves on in real time from its last report as well, so a preview close behind it glides instead of stopping at the reported edge until the next event. A producer in real time adds one frame per frame interval, so that edge is at most one frame ahead of the real one; when the producer stops, the preview holds at its newest frame and reports `buffering`. The frames read nothing from native. Paused, seeking, buffering and ended show the reported position.

### `useVideoPreviewProgress(player)`

```ts
export function useVideoPreviewProgress(
  player: VideoPreviewPlayer | null
): { positionUs: number; durationUs: number | null };
```

```ts
const { positionUs, durationUs } = useVideoPreviewProgress(player);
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

Starts or resumes playback. After `ended`, restarts from the beginning (or loops when `setLoop(true)`).

### `player.pause()`

```ts
pause(): Promise<void>;
```

```ts
await player.pause();
```

Pauses at the current position. No-op if already paused or destroyed.

### `player.seekTo(positionUs, options?)`

```ts
seekTo(
  positionUs: number,
  options?: { mode?: VideoPreviewSeekMode }
): Promise<VideoPreviewSeekResult>;
```

```ts
await player.seekTo(1_500_000, { mode: 'closestKeyframe' });
```

Seeks to `positionUs`. Modes: `exact` (default), `keyframe`, `closestKeyframe` (use while scrubbing; `exact` on release). Resolves when the frame is shown: `completed`, or `clamped` when the target was outside the seekable window (it went to the nearest end). A seek command made before the frame is shown replaces it: the first one resolves `superseded` (its `actualUs` is where the newer one goes). `requestedUs` is the position asked for, `actualUs` the frame shown (an exact seek shows the frame nearest to the target, on every platform and display decoder, also in a stream with B-frames whose frames are decoded in another order than they are shown). A `destroy()` while the seek runs rejects it with `VIDEO_PREVIEW_DESTROYED`. A seek always settles: if the decoder loses the frame an exact seek lands on, the nearest frame it still shows is the result (on iOS the software display decoder reports it after 16 later frames or 250 ms), and if it shows no frame at all, the seek settles one second after the whole stream was fed, `actualUs` being the target.

### `player.seekBy(deltaUs, options?)`

```ts
seekBy(
  deltaUs: number,
  options?: { mode?: VideoPreviewSeekMode }
): Promise<VideoPreviewSeekResult>;
```

```ts
await player.seekBy(-2_000_000);
```

Relative seek from the current position (negative is backward). Same modes as `seekTo`; the result's `requestedUs` is the target (current position plus `deltaUs`), `actualUs` where it went.

### `player.seekToLiveEdge()`

```ts
seekToLiveEdge(): Promise<VideoPreviewSeekResult>;
```

```ts
await player.seekToLiveEdge();
```

Jumps to the live edge minus `live.targetLatencyMs` and follows the edge again. The result's `requestedUs` is the edge, `actualUs` the position it went to. Offline clips reject with `VIDEO_PREVIEW_INVALID_STATE`.

### `player.stepFrame(direction)`

```ts
stepFrame(direction: 1 | -1): Promise<VideoPreviewSeekResult>;
```

```ts
await player.stepFrame(1);
```

Steps one decoded frame forward (`1`) or back (`-1`). Pauses if playing. `direction` must be `1` or `-1`. Resolves when the frame is shown (or `superseded` by a newer seek command); `requestedUs` and `actualUs` of the result are that frame's time (the current one at either end of the clip).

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

### `player.getStatus()`

```ts
getStatus(): Promise<VideoPreviewStatus>;
```

```ts
const snap = await player.getStatus();
```

Fresh native status (state, position, audio, stats; times in microseconds). Prefer `useVideoPreviewStatus` in React; use this for a one-shot read.

### `player.updateComposition(composition)`

```ts
await player.updateComposition({ segments: [{ fromUs: 0, toUs: 3_000_000 }] });
```

Replaces the composition of a player made with one, while it plays ([Composition](#composition)). Resolves with the new status. Rejects with `VIDEO_PREVIEW_INVALID_ARGUMENT` for a malformed composition (the export's rules for segments and overlays), before anything changes. The view's compositor takes the new composition first and the player only after it did: an update right after the view attached waits until the compositor started; one it cannot take (`VIDEO_PREVIEW_INVALID_STATE`: the compositor failed to start, or the view went) changes nothing. The images are decoded and the timing and sound are planned while the preview goes on playing (the sound does not stop during an update of the overlays).

### `player.captureFrame(options?)`

```ts
captureFrame(options?: { compareTo?: OfflineImageBufferRef }): Promise<VideoPreviewFrameCapture>;
```

```ts
const cap = await player.captureFrame({ compareTo: exportFrame });
// { image, width, height, sourcePtsUs, sourceFrameIndex, outputPtsUs, difference?: { psnrDb, maxError, meanError } }
await releasePipelineImageBuffer(cap.image);
```

The compositor's last presented picture (its canvas: the export's picture of that frame, at the export's size, before the scale into the view) as a new one-frame offline image buffer, with the clip's frame it shows (`sourcePtsUs`, `sourceFrameIndex`; in a composition the source frame of that output frame, -1 for a blank or a frame of another source) and its time on the preview's timeline (`outputPtsUs`: the output time of a composition). With `compareTo` (an image of the same size) the per-channel difference is measured natively. `VIDEO_PREVIEW_INVALID_STATE` without a view, with the legacy renderer, before the first frame or while the preview shows HDR (`dynamicRange` resolved to `'hlg'` / `'pq'`); `VIDEO_PREVIEW_INVALID_ARGUMENT` when `compareTo` has another size.

`stats`: `framesRendered` frames shown, `framesDropped` frames that missed their time (Android: released too late; iOS: handed to the display more than a frame after their time), `audioUnderruns` how often the sound output ran dry while playing (Android: the AudioTrack's own count; iOS: the output played everything written before the sound's end and nothing new came for 50 ms), `avOffsetMs` how far the picture runs behind (negative) or ahead of the clock, averaged.

### `player.addListener(type, listener)`

```ts
addListener<T extends VideoPreviewEventType>(
  type: T,
  listener: (e: VideoPreviewEventOf<T>) => void
): () => void;
```

```ts
const off = player.addListener('progress', (e) => console.log(e.positionUs));
```

Subscribes to one event type. Returns an unsubscribe. Create-time `onAudioUnavailable` / `onError` avoid a listener race; see [JS Events](#js-events).

### `player.destroy()`

```ts
destroy(): Promise<void>;
```

```ts
await player.destroy();
```

Destroys the native session and frees the display decoder slot. Idempotent. Destroy the player before `releasePipelineVideoBuffer`.

## JS Events

Native channel `SherpaOnnxVideoPreviewEvent`. Subscribe with `player.addListener(type, handler)` (returns an unsubscribe). `useVideoPreviewStatus(player)` already listens for UI state.

Create-time (no listener race): `onAudioUnavailable`, `onError` on `createVideoPreviewPlayer`.

| `type` | When | Notes |
| --- | --- | --- |
| `stateChanged` | idle → preparing → ready / playing / paused / seeking / buffering / ended / error / destroyed | `state`, `previousState`, `positionUs`. `buffering`: a recording live buffer has no newer frame yet (see [Live buffers](#createvideopreviewplayersource-options)) |
| `progress` | while playing (interval `progressIntervalMs`, default 250) | `positionUs`, `seekableRange`, `liveEdgeUs` |
| `firstFrameRendered` | first decoded frame after create or seek | `positionUs` |
| `videoSizeChanged` | with the first frame, when the size changed since the last event (the size is also in `status.videoSize` from create) | `width`, `height`: the canvas, or the clip's upright size; also `onVideoSizeChanged` |
| `seekCompleted` | seek finished (its frame is shown) | `result` (`status` `completed` / `clamped`, `requestedUs` as asked, `actualUs` the frame shown), `mode` |
| `seekClamped` | request was clamped to the seekable window | `requestedUs`, `actualUs`, `reason` |
| `positionEvicted` | a bounded live buffer dropped the data under the playhead | `previousUs` (where it was), `newUs` (the oldest keyframe kept); play state kept |
| `liveEdgeResynced` | a preview following a recording live buffer fell more than `live.maxLatencyMs` behind and jumped back | `lagMs` (how far behind), `newUs` (edge minus `targetLatencyMs`) |
| `audioUnavailable` | no track / unsupported codec / decode or output failed | video continues; also `onAudioUnavailable` |
| `audioInterrupted` | Android audio focus loss (`focusLoss`), iOS audio session interruption (`sessionInterruption`) | `reason`; the preview pauses and `status.audio` is `interrupted` until the next `play()` |
| `ended` | playhead reached EOS and `loop` is off | with `loop: true` the player seeks to start instead |
| `error` | renderer / invalid state | `code`, `message`; also `onError` |

```ts
const off = player.addListener('progress', (e) => {
  console.log(e.positionUs, e.seekableRange);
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

Missing or unsupported **audio** does not reject `create` / `play` unless `audio: { source: 'track', required: true }`. Those cases emit `audioUnavailable` (and `initialStatus.audio.status === 'unavailable'`) while video continues.

| Code | Typical cause |
| --- | --- |
| `VIDEO_PREVIEW_INVALID_ARGUMENT` | Bad options (also a malformed `composition`, `renderer: 'legacy'` or a live buffer with one): non-finite `startAtUs` / seek / latency, `volume` outside `0…1`, `progressIntervalMs` outside `50…5000`, `maxLatencyMs <= targetLatencyMs`, `stepFrame` not `1` / `-1`. |
| `VIDEO_PREVIEW_NOT_FOUND` | Unknown `playerId` (already destroyed, or never created). |
| `VIDEO_PREVIEW_DESTROYED` | Any method after `destroy()` except another `destroy()` (idempotent). |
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
| `VIDEO_DECODER_UNAVAILABLE` | No usable display decoder for the resolved `decodePolicy`, or none for a source of the composition (a video, a layer image). Do not retry the same policy. See [Decoder budget](#decoder-budget). |
| `VIDEO_SW_DECODER_DISABLED` | `software` / bundled SW requested but `ffmpeg-vsw` is not present. |
| `VIDEO_CODEC_UNSUPPORTED` | Video codec not H.264/HEVC/VP9, or the display path cannot build format extras (e.g. HEVC/AVC params on iOS). iOS has no VideoToolbox VP9 — display uses bundled `ffmpeg.vp9`. |
| `VIDEO_FRAME_EVICTED` | Live ring dropped the PTS under the playhead (`positionEvicted`). Raise `ringMs` or use `retention: 'session'`. |
| `VIDEO_DECODER_BUDGET_EXCEEDED` | A composition (`composition.layers`, `segments[].source`) keeps more videos open than the device decodes at once (`getMaxConcurrentVideoDecoders()`). Rejected by `createVideoPreviewPlayer` / `updateComposition`; the player keeps its composition. |
| `VIDEO_GPU_UNAVAILABLE` | A composition or `renderer: 'compositor'` without a GPU compositor on the device. |
| `VIDEO_COMPOSE_TEXT_FAILED` | The platform text engine is missing or failed on one of the `texts`. |
| `VIDEO_COMPOSE_INTERNAL_ERROR` | A compositor pipeline invariant failed (an SDK bug); recreate the player. |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | Process decoded-frame cap. Unusual for preview alone. See [Decoder budget](#decoder-budget). |
