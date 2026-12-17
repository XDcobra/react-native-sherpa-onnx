# Video preview (`videopreview`)

## Introduction

**Play a `VideoBuffer`** (offline or live) in a native view: play, pause, seek, frame step, the clip's sound or a mix, and the same picture `exportVideo` makes (compositions, canvas, texts, looks).

**Import path:** `react-native-sherpa-onnx/videopreview`

The player object is independent of the view: create the player, then attach `<VideoPreviewView player={player} />`. Buffers come from [Pipeline video buffers — offline](videobuffer-offline.md) and [live / streaming](videobuffer-streaming.md).

![The example app's preview screen: a clip in a VideoPreviewView with a scrubber, play, ±2 s seek and frame step buttons](./images/videobuffer-videopreview.png)

*Screenshot: the example app's preview screen — a `VideoPreviewView` with a position scrubber, Play, −2 s / +2 s (`seekBy`) and previous / next frame (`stepFrame`) buttons.*

Times on the preview's timeline (positions, durations, seeks, ranges, event times) are microseconds (`…Us`), as in `exportVideo` and the mixer; wall-clock readouts (`progressIntervalMs`, `nativeTimestampMs`, `lagMs`, the live latencies, A/V offsets, render times) are milliseconds (`…Ms`).

## Quick start

```tsx
import {
  createVideoPreviewPlayer,
  useVideoPreviewStatus,
  VideoPreviewView,
} from 'react-native-sherpa-onnx/videopreview';

const player = await createVideoPreviewPlayer(video, {
  audio: { source: 'track' }, // default; { source: 'none' } for a silent picture
  onAudioUnavailable: (e) => console.log('no sound:', e.reason), // the picture keeps playing
});

// In a component:
const status = useVideoPreviewStatus(player);
<VideoPreviewView player={player} resizeMode="contain" />;

await player.play();
await player.seekTo(1_500_000); // 1.5 s
await player.stepFrame(1); // pauses, next frame
await player.destroy(); // before releasePipelineVideoBuffer(video)
```

| UI | API |
| --- | --- |
| Play / resume / restart after `ended` | `player.play()` |
| Pause | `player.pause()` |
| Seek | `player.seekTo(positionUs)` / `player.seekBy(deltaUs)` |
| Scrub | `seekTo(positionUs, { mode: 'closestKeyframe' })` while dragging, `seekTo(positionUs)` on release |
| Frame step | `player.stepFrame(1)` / `player.stepFrame(-1)` (a playing preview pauses) |
| Live edge | `player.seekToLiveEdge()` |

The pattern: **create the player → attach a view → drive it → `destroy()` it before the buffer is released**.

## API reference

All signatures below are exported from `react-native-sherpa-onnx/videopreview`.

### `createVideoPreviewPlayer(source, options?)`

```ts
function createVideoPreviewPlayer(
  source: PipelineVideoBufferIdSource,
  options?: VideoPreviewPlayerOptions
): Promise<VideoPreviewPlayer>;
```

```ts
const player = await createVideoPreviewPlayer(video, { loop: true });
```

Opens a preview of an offline, finished live or recording live buffer. `player.initialStatus` already holds the start position, the seekable range and the audio status, so a UI can render before the first event. Pass a `composition` to preview an edit, `canvas` / `fit` / `crop` to frame it like an export, `texts` to show the captions an export burns in.

**`options`** (`VideoPreviewPlayerOptions`)

| Field | Default | Meaning |
| --- | --- | --- |
| `audio` | `{ source: 'track' }` | The clip's track, or `{ source: 'none' }`. `{ source: 'track', required: true }` rejects create when there is no playable sound (see [Audio](#audio)). |
| `startAtUs` | `0` | Where an offline clip (or a finished live buffer) starts, clamped to the clip. The first frame shown is the one nearest to it. |
| `live.startAt` | `'liveEdge'` | Recording live buffer: `'liveEdge'` starts at the edge minus `targetLatencyMs` and follows it; `'oldest'` starts at the oldest frame kept. |
| `live.targetLatencyMs` | `1000` | How far behind the edge a following preview plays. |
| `live.maxLatencyMs` | `targetLatencyMs + 2000` | Lag behind the edge at which a following preview jumps back (`liveEdgeResynced`). Must be above `targetLatencyMs`. |
| `volume` | `1` | Linear gain `0…1` of the preview's sound. |
| `muted` / `loop` | `false` / `false` | As the setters below. |
| `pauseOnBackground` | `true` | Pause when the app goes to the background; `false` keeps playing where the app runs there (see [App background](#app-background)). |
| `progressIntervalMs` | `250` | `progress` event interval, `50…5000`. |
| `decodePolicy` | `preferHardware` | Display decoder cascade (see [Decoder budget](#decoder-budget)). |
| `renderer` | `'auto'` | `'auto'` \| `'compositor'` \| `'platform'` (see [Renderer](#renderer)). |
| `composition` | — | Segments, blanks, overlays, layers and sound on an output timeline (see [Composition](#composition)). |
| `canvas`, `fit`, `crop` | — | The picture's frame, as for `exportVideo` (see [Canvas and picture size](#canvas-and-picture-size)). |
| `texts` | — | Texts and captions over the picture, as `exportVideo({ texts })`; fixed at create (see [Texts](#texts)). |
| `dynamicRange` | `'sdr'` | `'keepHdr'` shows an HDR clip as HDR where the display can (see [HDR and Log clips](#hdr-and-log-clips)). |
| `onVideoSizeChanged` | — | `({ width, height })`: right after create and whenever the picture size changes. |
| `onAudioUnavailable` | — | `VideoPreviewAudioUnavailableEvent`; registered before the native player exists, so the create-time event is not missed. |
| `onError` | — | `VideoPreviewError` of a runtime `error` event. |

Rejects with `VIDEO_PREVIEW_INVALID_ARGUMENT` for bad options, `VIDEO_PREVIEW_AUDIO_UNSUPPORTED` with `required: true` and no playable sound, `VIDEO_GPU_UNAVAILABLE` / `VIDEO_DECODER_BUDGET_EXCEEDED` for a composition the device cannot show.

### `useVideoPreviewPlayer(source, options?)`

```ts
function useVideoPreviewPlayer(
  source: PipelineVideoBufferIdSource | null,
  options?: VideoPreviewPlayerOptions
): VideoPreviewPlayer | null;
```

```ts
const player = useVideoPreviewPlayer(video, { loop: true });
```

A player owned by a component: created when `source` is set, `destroy()`ed on unmount or when the buffer id changes. A `null` source yields `null`. Create failures go to `options.onError` instead of throwing.

### `useVideoPreviewStatus(player, options?)`

```ts
function useVideoPreviewStatus(
  player: VideoPreviewPlayer | null,
  options?: { smoothPosition?: boolean }
): VideoPreviewStatus | null;
```

```ts
const status = useVideoPreviewStatus(player, { smoothPosition: true });
```

The status for UI (`state`, `positionUs`, `durationUs`, `seekableRange`, `liveEdgeUs`, `audio`, `stats`, `videoAttached`), kept current from the player's events. `stats`, `audio` and `videoAttached` are reread from native on state changes, seeks, the first frame and progress ticks (at most about four reads per second).

`smoothPosition: true` advances `positionUs` on every animation frame while `playing`, from the last reported position and its `nativeTimestampMs`, up to the end of the clip or the live edge and at most one second past the last report; a growing live edge advances the same way. It reads nothing from native. Paused, seeking, buffering and ended show the reported position.

### `useVideoPreviewProgress(player)`

```ts
function useVideoPreviewProgress(
  player: VideoPreviewPlayer | null
): { positionUs: number; durationUs: number | null };
```

```ts
const { positionUs, durationUs } = useVideoPreviewProgress(player);
```

Position and duration for a scrubber. `durationUs` is `null` while a live buffer's duration is unknown.

### `VideoPreviewView`

```ts
function VideoPreviewView(props: VideoPreviewViewProps): JSX.Element;
```

```tsx
<VideoPreviewView player={player} resizeMode="contain" />
```

The native surface that shows `player`. `player={null}` renders an empty `View`. The view lays itself out at the aspect of the picture (`status.videoSize`). It may attach to a live buffer before its producer delivered anything: the first frame shows when it arrives, and `videoAttached` stays `false` until then.

| Prop | Default | Meaning |
| --- | --- | --- |
| `resizeMode` | `'contain'` | `'contain'` \| `'cover'` \| `'stretch'`. |
| `androidViewType` | `'surfaceView'` | `'surfaceView'` (default) or `'textureView'`. A TextureView makes Android redraw part of the app's view tree on every video frame: a preview on it used about a third more CPU than the same preview on a SurfaceView on a low-end phone. A SurfaceView follows scale and press animations, scrolling, clipping in a parent and overlays correctly on API 29+, and keeps the first frame hidden until it shows (on API 29+: the view is transparent until the first frame, 0.4 s at most; below API 29 only a window that is not on screen yet, such as the app back from the background, stays closed, and a screen popped back to can show the empty surface for a moment). Use `'textureView'` only when the view itself needs alpha, rounded-corner outlines or similar that a SurfaceView cannot do. iOS ignores it. |

### `player.play()`

```ts
function play(): Promise<void>;
```

```ts
await player.play();
```

Starts or resumes playback; after `ended` it plays again from the start. Calling it while the preview already plays resolves without an error and changes nothing. Rejects with `VIDEO_PREVIEW_DECODER_BUSY` while a mounted view has no display decoder (see [Decoder budget](#decoder-budget)); otherwise it rejects only on a failed preview and after `destroy()` (`VIDEO_PREVIEW_DESTROYED`).

### `player.pause()`

```ts
function pause(): Promise<void>;
```

```ts
await player.pause();
```

Pauses at the current position. Calling it while the preview is not playing (ready, paused or ended) resolves without an error and changes nothing. It rejects only on a failed preview and after `destroy()` (`VIDEO_PREVIEW_DESTROYED`).

### `player.seekTo(positionUs, options?)`

```ts
function seekTo(
  positionUs: number,
  options?: { mode?: VideoPreviewSeekMode }
): Promise<VideoPreviewSeekResult>;
```

```ts
const { status, actualUs } = await player.seekTo(1_500_000);
```

Moves to a position and resolves when its frame is shown. Use `mode: 'closestKeyframe'` while a scrubber is dragged and the default `exact` on release. See [Seeking](#seeking).

### `player.seekBy(deltaUs, options?)`

```ts
function seekBy(
  deltaUs: number,
  options?: { mode?: VideoPreviewSeekMode }
): Promise<VideoPreviewSeekResult>;
```

```ts
await player.seekBy(-2_000_000);
```

A relative seek for skip buttons (negative is backward). The result's `requestedUs` is the target (current position plus `deltaUs`).

### `player.seekToLiveEdge()`

```ts
function seekToLiveEdge(): Promise<VideoPreviewSeekResult>;
```

```ts
await player.seekToLiveEdge();
```

Goes back to the edge of a recording live buffer (minus `live.targetLatencyMs`) and follows it again. The result's `requestedUs` is the edge, `actualUs` where the preview went. An offline buffer rejects with `VIDEO_PREVIEW_INVALID_STATE`.

### `player.stepFrame(direction)`

```ts
function stepFrame(direction: 1 | -1): Promise<VideoPreviewSeekResult>;
```

```ts
await player.stepFrame(-1);
```

One frame forward (`1`) or back (`-1`), for frame-accurate editing. A playing preview pauses. `requestedUs` and `actualUs` are that frame's time (the current one at either end of the clip).

### `player.setVolume(volume)`

```ts
function setVolume(volume: number): Promise<void>;
```

```ts
await player.setVolume(0.5);
```

Linear gain `0…1` of the preview's sound. Does not change `muted`.

### `player.setMuted(muted)`

```ts
function setMuted(muted: boolean): Promise<void>;
```

```ts
await player.setMuted(true);
```

Mutes or unmutes the sound; the picture keeps playing.

### `player.setLoop(loop)`

```ts
function setLoop(loop: boolean): Promise<void>;
```

```ts
await player.setLoop(true);
```

With `true` the end seeks to the start and plays on instead of emitting `ended`; an `ended` preview starts again at once.

### `player.getStatus()`

```ts
function getStatus(): Promise<VideoPreviewStatus>;
```

```ts
const { state, positionUs, stats } = await player.getStatus();
```

A one-shot read of the native status (state, position, audio, renderer and sync stats). In React, use `useVideoPreviewStatus`.

### `player.updateComposition(composition)`

```ts
function updateComposition(
  composition: VideoPreviewComposition
): Promise<VideoPreviewStatus>;
```

```ts
await player.updateComposition({ segments: [{ fromUs: 0, toUs: 3_000_000 }] });
```

Applies an edit to a player made with a `composition`, while it plays and without a restart; resolves with the new status. A malformed composition rejects with `VIDEO_PREVIEW_INVALID_ARGUMENT` before anything changes. See [Composition](#composition).

### `player.captureFrame(options?)`

```ts
function captureFrame(options?: {
  compareTo?: OfflineImageBufferRef;
}): Promise<VideoPreviewFrameCapture>;
```

```ts
const cap = await player.captureFrame({ compareTo: exportedFrame });
```

Reads back the picture the compositor presented last, at the export's size, into a new one-frame offline image buffer (release it when done), with the source frame it shows and its time on the preview's timeline. With `compareTo` (an image of the same size) the per-channel difference to it is measured natively, for example to check the preview against the export's frame. Rejects with `VIDEO_PREVIEW_INVALID_STATE` without a view, with the `'platform'` renderer (create the player with `renderer: 'compositor'`), before the first frame or while the preview shows HDR; with `VIDEO_PREVIEW_INVALID_ARGUMENT` when `compareTo` has another size.

### `player.addListener(type, listener)`

```ts
function addListener<T extends VideoPreviewEventType>(
  type: T,
  listener: (e: VideoPreviewEventOf<T>) => void
): () => void;
```

```ts
const off = player.addListener('ended', () => setShowReplay(true));
```

Subscribes to one event type and returns the unsubscribe function. See [JS Events](#js-events).

### `player.destroy()`

```ts
function destroy(): Promise<void>;
```

```ts
await player.destroy();
```

Stops playback and frees the native player, its display decoder and a mixer it made for a composition. Idempotent. Destroy the player before `releasePipelineVideoBuffer`; any other method afterwards rejects with `VIDEO_PREVIEW_DESTROYED`.

## Seeking

- **Modes.** `exact` (default) shows the frame nearest to the target, also in streams with B-frames. `keyframe` and `closestKeyframe` show a keyframe, which is faster while scrubbing.
- **Result.** A seek resolves when its frame is shown: `status: 'completed'`, or `'clamped'` when the target was outside the seekable range and the preview went to its nearest end. `requestedUs` is the position asked for, `actualUs` the frame shown.
- **Superseded.** A newer seek command (`seekTo`, `seekBy`, `stepFrame`, `seekToLiveEdge`) made before the frame is shown replaces it: the older one resolves `'superseded'`, its `actualUs` being where the newer one goes.
- **Always settles.** If no frame is shown for the target, the seek still resolves, with the nearest frame shown or `actualUs` set to the target. A `destroy()` during a seek rejects it with `VIDEO_PREVIEW_DESTROYED`.
- On Android, if posting the seek fails, the command rejects and a later callback for that request has no effect.
- Reverse playback is not supported (`playbackRate` is always `1`); seek backwards instead.

## Live buffers

- **Following the edge.** A preview that starts at the edge, or after `seekToLiveEdge()`, follows it (`atLiveEdge: true`). If it falls more than `live.maxLatencyMs` behind, it jumps to the edge minus `targetLatencyMs`, plays on and emits `liveEdgeResynced`. A pause or a seek elsewhere stops following; play goes on from there.
- **Buffering.** When the clock of a playing preview reaches the newest frame of a recording buffer, the state becomes `buffering`: the last frame stays, the sound pauses, the position holds at the edge. It goes back to `playing` once about 300 ms more arrived or the buffer finished. A pause while buffering pauses at once.
- **Evicted data.** A bounded live buffer (`retention: 'none'`, or `{ mode: 'maxDuration', maxMs }`) drops its oldest frames. When it drops the data under the playhead, the preview moves to the oldest keyframe still held and emits `positionEvicted { previousUs, newUs }`; a playing preview keeps playing, a paused one stays paused. `seekableRange` is what the ring and the spool still hold.
- **Finish.** When the buffer finishes, `durationUs` is known and the end of the buffer ends playback.

## Audio

The default `audio: { source: 'track' }` plays the clip's track. When there is no track, the codec is not supported (for example AC-3), or the decoder or the sound output fails, **the picture continues**:

1. `initialStatus.audio.status === 'unavailable'` (for a create-time cause);
2. `options.onAudioUnavailable` and the event `audioUnavailable` fire;
3. from then on `status.audio` is `{ status: 'unavailable', reason, code, codec }`.

A failure while the preview runs (`decodeFailed`, `outputFailed`) keeps the play state: a paused preview stays where it is, a playing one plays on without sound. With `audio: { source: 'track', required: true }` create rejects with `VIDEO_PREVIEW_AUDIO_UNSUPPORTED` instead, and a later failure moves the player to `error`.

An audio focus loss (Android) or audio session interruption (iOS) pauses the preview and emits `audioInterrupted`; `status.audio` is `interrupted` until the next `play()`.

### App background

| | Going to the background | Back in the foreground |
| --- | --- | --- |
| `pauseOnBackground: true` (default) | Pauses. A seek that runs ends paused (it still settles). | Stays paused; `play()` goes on. |
| `pauseOnBackground: false`, Android, or iOS with the `audio` background mode | Keeps playing. | Plays on. |
| `pauseOnBackground: false`, iOS without the `audio` background mode | Holds (state `paused`): iOS suspends the app, nothing plays there. | Plays on from where it held, after a seek there (`seekCompleted`). A `pause()` in the meantime keeps it paused. |

On iOS the sound output is fed again whenever it may have lost what it held: when the system flushed it (a route or output change) a playing preview seeks to its position and plays on, a paused one does that on its next `play()`. A preview whose clock stands still after the return from the background (it was asked to play) restarts the same way.

**A mix as the sound.** `mixer.attachToPreview(player)` ([audiomix.md](./audiomix.md)) plays a mix instead of the clip's track: the preview's position is the mix position, play / pause / seek of the preview drive it, and plan updates apply while it plays. `attachToPreview(null)` gives the track back. The clip needs a playable audio track (`VIDEO_PREVIEW_AUDIO_UNSUPPORTED` otherwise).

`status.stats.audioUnderruns` counts how often the sound output ran dry while playing (0 where the platform does not report it).

To feed a clip's sound to STT and other pipeline features, extract it into an AudioBuffer with `createOfflineAudioBufferFromVideo` / `createLiveAudioBufferFromLiveVideo` ([offline](videobuffer-offline.md), [live](videobuffer-streaming.md)); the preview does not play through an AudioBuffer.

## Composition

`createVideoPreviewPlayer(video, { composition })` plays what an export of the same description makes: ranges of the clip and blanks, other videos and stills, layers, overlays and the sound, on the **output timeline**. Position, `durationUs`, seeks, `stepFrame`, `loop` and the end are all in output time, and the picture at time *t* is the frame `exportVideo` writes there.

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

**`composition`** (`VideoPreviewComposition`)

| Field | Default | Meaning |
| --- | --- | --- |
| `segments` | the whole clip | As [`exportVideo`](./videobuffer-offline.md#exportvideovideo-output-format-options)'s: ranges of the clip and blanks played back to back (any order, repeats allowed), each lasting whole frames. |
| `overlays` | — | As `exportVideo`'s: images over the picture, `fromUs` / `toUs` on the output timeline (also over blanks). |
| `layers`, `segments[].source` | — | As `exportVideo`'s: videos and images over the segments, segments of other videos and still images. Their files stay open while the composition plays. |
| `canvas`, `fit`, `crop` | the player's | As `exportVideo`'s. The view takes the composition's canvas. |
| `colorOverride`, `lut` | — | The default look of the clip segments, as `exportVideo`'s (a segment's or layer's own look wins). |
| `audio` | `{ source: 'track' }` | `{ source: 'track' }`: the clip's track cut like the picture, every segment's own file and the video layers at their `volume`. `{ source: 'none' }`: silent. `{ mix }`: a `MixPlan` (the player makes a mixer and destroys it with itself) or an `AudioMixer` you made; its time 0 is output time 0. The sound is cut or padded with silence to the length of the picture. |

Rules:

- A composition needs an **offline** buffer (a live one rejects with `VIDEO_PREVIEW_INVALID_ARGUMENT`) and the compositor: `renderer: 'auto'` then always means the compositor, `'platform'` rejects with `VIDEO_PREVIEW_INVALID_ARGUMENT`, and a device without a GPU compositor rejects with `VIDEO_GPU_UNAVAILABLE`.
- Every video of the composition keeps a decoder open while it plays: a preview shows at most `getMaxConcurrentVideoDecoders()` videos in all, else create / `updateComposition` rejects with `VIDEO_DECODER_BUDGET_EXCEEDED` and the player keeps its composition. `stats.renderer.decoders` lists every source's decoder with its tier.
- Set it before a view is attached: pass it at create, then change it with `updateComposition`.

**Updates.** `player.updateComposition(composition)` replaces it while the preview runs:

- the same frames with other overlays only swap the scene;
- changed segments restart the **picture** at the same output time (a few frames late until it catches up with the clock) and never touch the sound;
- a mix plan goes into the player's mixer with `updatePlan` (a short crossfade, no gap).

An update right after a view attached waits until the view's compositor started; one it cannot take (`VIDEO_PREVIEW_INVALID_STATE`: the compositor failed to start, or the view went) changes nothing.

**Seams.** A seam that jumps to another place in the clip makes the decoder restart from a keyframe: the picture holds the last frame and then drops frames to catch up with the clock. The sound does not wait: across a seam it is sample for sample what the offline render of the same plan makes (a hard cut, as in the export). A seam that continues the clip is not a jump.

`status.composition` carries `durationUs`, `frames`, `fps`, `pieces`, `overlays` and the kind of sound (`'track'`, `'none'`, `'mix'`).

### A/V sync readout

`status.stats.sync` (compositions; `null` before a frame was shown) measures, for every frame handed to the display, the sound heard at its present time minus the frame's output time, from the audio output's own timestamps. Only frames shown while the sound plays count: not the first 1.5 s after a start or seek, and not a picture that runs on after the end of the sound.

| Field | Meaning |
| --- | --- |
| `offsetMs` / `windowMaxAbsMs` | Mean and largest \|offset\| of the last second (+ = the sound is ahead of the picture). |
| `meanMs` / `maxAbsMs` | The same over the whole run. |
| `driftMsPerMin` | Slope of the offset over the run. |
| `frames` / `frameMs` | Frames measured, and the length of one frame. |

A bias of a frame or less and a drift near zero mean the picture keeps to the sound the output reports.

## Renderer

The picture is drawn by one of two renderers, chosen with `renderer` at create:

| `renderer` | What draws the picture |
| --- | --- |
| `'platform'` | The decoder straight into the platform's video layer, no compositing: Android MediaCodec into the view's surface (the bundled FFmpeg decoder as the fallback), iOS VideoToolbox into an `AVSampleBufferDisplayLayer`. A plain display with the widest decoder support (hardware and software decode) and the lowest cost. No composition, canvas, texts, HDR tone mapping or `captureFrame`. |
| `'compositor'` | The GPU compositor: the same picture `exportVideo` makes (rotation, mirror, the export's frame rule), presented at the player's clock on the display's vsync. Needed for compositions, canvas framing, texts, looks, HDR and `captureFrame`. No GPU compositor → `VIDEO_GPU_UNAVAILABLE`. |
| `'auto'` (default) | `'platform'`, unless the player is created with something only the compositor does: a `composition`, `texts`, `canvas` / `fit` / `crop`, `dynamicRange: 'keepHdr'`, an HDR / Log clip, or on Android a mirrored clip (the platform surface cannot mirror). Then `'compositor'`. If the compositor cannot start on the device's GPU, the view falls back to the platform renderer once. |

Only the compositor can do these, so a player created without them cannot take them later: `captureFrame` on a player the platform renderer shows rejects with `VIDEO_PREVIEW_INVALID_STATE` (`captureFrame needs the compositor renderer: create the player with renderer: 'compositor'`), and `updateComposition` once its view runs the clip without a composition rejects with `VIDEO_PREVIEW_INVALID_STATE` too (`VIDEO_PREVIEW_INVALID_ARGUMENT` with an explicit `'platform'`). Create the player with `renderer: 'compositor'` (or with the composition) when you need them.

**Display sleep (iOS).** The platform renderer keeps the display awake only while the preview plays sound you can hear: a muted preview, volume 0, or a clip without audio lets the screen dim and lock. The compositor never holds the display awake.

`status.stats.renderer` (`null` before a view attached) reports what runs: `kind` and the `requested` mode, the frame rate over the last second, presented and dropped frames, the decoders and how their frames reach the GPU, whether the decoder fell back to software once (`fellBack`), and for the compositor the GPU time and render time per frame, the GPU, and the picture and view sizes.

```ts
const player = await createVideoPreviewPlayer(video, { renderer: 'compositor' });
const { stats } = await player.getStatus();
console.log(stats.renderer?.fps, stats.renderer?.gpuMsPerFrame, stats.renderer?.decoders);
```

**Back from the background (iOS).** When the system drops a decoder while the app is in the background, the compositor reopens the decoders and the preview seeks to where it was (a `seekCompleted` event), so the picture goes on. After three losses in a row before a frame was shown, it reports `VIDEO_PREVIEW_RENDER_FAILED`.

### Canvas and picture size

`createVideoPreviewPlayer(video, { canvas, fit, crop })` shows the clip framed as `exportVideo` does with the same options (a canvas with a blur or color background, `fit: 'fill' | 'fit'`, a `crop`), so `captureFrame({ compareTo })` against the export's frame is exact. A framed preview needs the compositor (`renderer: 'platform'` → `VIDEO_PREVIEW_INVALID_ARGUMENT`).

`status.videoSize` is the size of the picture: the canvas, or the clip's upright size (rotation applied) without one; `null` while unknown (a live buffer before its first frame). The view lays itself out at its aspect. `onVideoSizeChanged` (and the event `videoSizeChanged`) reports it right after create and whenever it changes.

```ts
const player = await createVideoPreviewPlayer(video, {
  canvas: { width: 1080, height: 1350, background: { blur: { radius: 0.03 } } },
  fit: 'fit',
  onVideoSizeChanged: ({ width, height }) => setAspect(width / height),
});
```

### Texts

`texts: VideoText[]` draws the same texts and captions as `exportVideo({ texts })` over the picture, so the preview shows what the export burns in (see [videobuffer-offline.md](./videobuffer-offline.md#exportvideovideo-output-format-options)). Times are on the timeline the preview plays: the clip's own (0 = its first frame), or a composition's output timeline. Only the compositor draws texts (`renderer: 'platform'` → `VIDEO_PREVIEW_INVALID_ARGUMENT`). A `style.fontFile` must be `{ kind: 'fs', path }`. The texts are fixed at create.

### HDR and Log clips

By default (`dynamicRange: 'sdr'`) the preview shows HDR (HLG, PQ, Dolby Vision 8.4) and Apple Log clips as the export's SDR picture. `dynamicRange: 'keepHdr'` shows them as HDR where the display can: on iOS 16+ with an EDR screen, in the clip's own format (HLG or PQ) on a 10-bit canvas. Everywhere else, Android included, it stays SDR. `stats.renderer.dynamicRange` (`'sdr'`, `'hlg'`, `'pq'`) and `dynamicRangeReason` say what the preview shows and why. LUTs and `colorOverride` show as in the export. On iOS, the player keeps cached LUT files readable until the composition is replaced or the player is destroyed.

```ts
const player = await createVideoPreviewPlayer(hdrClip, { dynamicRange: 'keepHdr' });
const { stats } = await player.getStatus();
// stats.renderer ≈ { kind: 'compositor', dynamicRange: 'hlg', dynamicRangeReason: 'HDR display', … }
```

## Decoder budget

A preview with a mounted view takes one **display** slot (`hwVideoDisplay`); OCR, image-from-video and `exportVideo` take **decode** slots (`hwVideoDecode`). RAM classes and the decoded-frame cap: [videobuffer-offline.md — Budgets](videobuffer-offline.md#budgets). Policies: [codecs.md](./codecs.md).

| Job | Slot | Default `max` | Override |
| --- | --- | --- | --- |
| Preview (`createVideoPreviewPlayer`) | `hwVideoDisplay` | `1` (every RAM class) | `configureCodecs({ budgets: { hwVideoDisplay } })` **1–4**, or `decodePolicy` at create |
| OCR / `createOfflineImageBufferFromVideo` / `exportVideo` decode | `hwVideoDecode` | `1` low / mid, `2` high / veryHigh | `configureCodecs({ budgets: { hwVideoDecode } })` **1–4** |

`getCodecInfo()` reports `ramClass` and each slot's `max` / `inUse`. Raising a slot does not raise the decoded-frame cap.

| `decodePolicy` | Display decoder |
| --- | --- |
| `preferHardware` (default) | The platform's hardware decoder, else its software decoder. |
| `hardware` | Hardware only, never a software decoder. A clip no hardware decoder can show (a device without one, or a stream such as 10-bit HDR that the display path or the decoder does not take) ends the preview in `error` with `VIDEO_DECODER_UNAVAILABLE`, and `play()` rejects with it. It also holds when the hardware decoder takes the packets and produces no picture: no switch to software. |
| `software` | A software decoder (the bundled one needs `ffmpeg-vsw`, else `VIDEO_SW_DECODER_DISABLED`). |

| Code | Means | What to do |
| --- | --- | --- |
| `VIDEO_PREVIEW_DECODER_BUSY` | A view attached while every display decoder the `decodePolicy` allows is taken (with `preferHardware`: the hardware display slot and the software decode slot). | The view stays empty (`videoAttached: false`) and takes a decoder by itself when one is freed; `play()` rejects with this code until then. `destroy()` the other preview (or unmount its view), wait for `subscribeCodecEvents` `slotFreed`, or raise `hwVideoDisplay`. A preview without a mounted view needs no display slot and plays its sound. |
| `VIDEO_DECODER_UNAVAILABLE` | No usable display decoder for the policy. The preview is in `error` (an `error` event) and `play()` rejects with it. | Do not retry the same `decodePolicy`; the default `preferHardware` already falls back. |
| `VIDEO_MEMORY_BUDGET_EXCEEDED` | Process-wide decoded-frame cap. | Release other clips / ImageBuffers. A preview alone rarely hits it; parallel export or `'all'` sampling is the usual trigger. |

## JS Events

Subscribe with `player.addListener(type, listener)` (returns an unsubscribe); `useVideoPreviewStatus` already listens for UI state. Create-time callbacks avoid a listener race:

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onAudioUnavailable` | `VideoPreviewAudioUnavailableEvent` | as `audioUnavailable` | also for a create-time cause |
| `onError` | `VideoPreviewError` | as `error` | |
| `onVideoSizeChanged` | `{ width, height }` | right after create, then as `videoSizeChanged` | |

| Event type | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `stateChanged` | `state`, `previousState`, `positionUs` | idle → preparing → ready / playing / paused / seeking / buffering / ended / error / destroyed | `buffering`: see [Live buffers](#live-buffers) |
| `progress` | `positionUs`, `seekableRange { startUs, endUs }`, `liveEdgeUs`, `nativeTimestampMs` | while playing, every `progressIntervalMs` (default 250) | `liveEdgeUs` is `null` offline; `nativeTimestampMs` is when the values were true (`Date.now()` scale) |
| `firstFrameRendered` | `positionUs` | first frame after create or a seek | |
| `videoSizeChanged` | `width`, `height` | with the first frame, and when the size changes | the canvas, or the clip's upright size |
| `seekCompleted` | `result` (`VideoPreviewSeekResult`), `mode` | a seek's frame is shown | see [Seeking](#seeking) |
| `seekClamped` | `requestedUs`, `actualUs`, `reason` (`'beforeStart'` \| `'afterLiveEdge'`) | a target was outside the seekable range | |
| `positionEvicted` | `previousUs`, `newUs` | a bounded live buffer dropped the data under the playhead | play state kept |
| `liveEdgeResynced` | `lagMs`, `newUs` | a following preview fell more than `live.maxLatencyMs` behind and jumped back | `newUs`: the edge minus `targetLatencyMs` |
| `audioUnavailable` | `reason`, `code`, `message`, `codec`, `atUs`, `videoContinues` | no track, unsupported codec, decode or output failed | the picture continues; see [Audio](#audio) |
| `audioInterrupted` | `reason` (`'focusLoss'` \| `'sessionInterruption'`) | Android audio focus loss, iOS session interruption | the preview pauses |
| `ended` | — | the end is reached with `loop` off, after the last frame was shown (or dropped as late) | with `loop: true` the preview starts again instead |
| `error` | `code`, `message` | a runtime failure | also `onError` |

Shapes: [Types and constants](#types-and-constants).

```ts
const offProgress = player.addListener('progress', (e) => {
  console.log(e.positionUs, e.seekableRange.endUs);
});
const offEnded = player.addListener('ended', () => setShowReplay(true));
// …
offProgress();
offEnded();
```

Live ring events (frames appended, eviction, finish) are on the video buffer: [videobuffer-streaming.md — JS Events](videobuffer-streaming.md#js-events).

## Error codes

- Import `VideoPreviewErrorCode` as a type from `react-native-sherpa-onnx/videopreview` for the corresponding code strings. It includes forwarded video-buffer codes.

Rejections are `VideoPreviewError` (`code`: a `VideoPreviewErrorCode`, which includes forwarded buffer errors; `message`). A missing or unsupported **audio** track does not reject `create` / `play` unless `audio: { source: 'track', required: true }`; it emits `audioUnavailable` and the picture continues.

| Code | Meaning |
| --- | --- |
| `VIDEO_PREVIEW_INVALID_ARGUMENT` | Bad options: a non-finite `startAtUs`, seek position or latency, `volume` outside `0…1`, `progressIntervalMs` outside `50…5000`, `maxLatencyMs <= targetLatencyMs`, `stepFrame` not `1` / `-1`; a malformed `composition`, a composition on a live buffer, `renderer: 'platform'` with a composition, canvas or texts; `captureFrame` `compareTo` of another size. |
| `VIDEO_PREVIEW_NOT_FOUND` | Unknown player (never created, or already destroyed natively). |
| `VIDEO_PREVIEW_DESTROYED` | A method after `destroy()` (another `destroy()` is a no-op). |
| `VIDEO_PREVIEW_INVALID_STATE` | A command not legal in the current state (`seekToLiveEdge` on an offline buffer, `captureFrame` without a view or frame, `updateComposition` the compositor could not take). Also the code of a native error code the preview does not know (see below). |
| `VIDEO_PREVIEW_DECODER_BUSY` | Every display decoder is taken while a view is attached. See [Decoder budget](#decoder-budget). |
| `VIDEO_PREVIEW_RENDER_FAILED` | The view's surface or the first present failed, or the decoder was lost repeatedly (iOS background). |
| `VIDEO_PREVIEW_AUDIO_UNSUPPORTED` | `required: true` and the track is absent, not decodable, or its output cannot open; `attachToPreview` on a clip without a playable track. |
| `VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED` | The sound output cannot open or died. Default: the picture continues (`audioUnavailable`); with `required: true` an error. |
| `VIDEO_NO_AUDIO_TRACK` | The clip has no audio (`audioUnavailable` `reason: 'absent'`). |
| `VIDEO_AUDIO_CODEC_UNSUPPORTED` | The track's codec is not in the SDK's FFmpeg build, e.g. AC-3 (`reason: 'unsupportedCodec'`). |
| `VIDEO_AUDIO_DECODE_FAILED` | The sound's decoder failed (`reason: 'decodeFailed'`). |
| `VIDEO_DECODER_UNAVAILABLE` | No usable display decoder for the `decodePolicy`, or none for a source of the composition. Do not retry the same policy. |
| `VIDEO_DECODER_BUDGET_EXCEEDED` | A composition keeps more videos open than the device decodes at once (`getMaxConcurrentVideoDecoders()`); the player keeps its composition. |
| `VIDEO_GPU_UNAVAILABLE` | A composition or `renderer: 'compositor'` on a device without a GPU compositor. |
| `VIDEO_COMPOSE_TEXT_FAILED` | The platform text engine is missing or failed on one of the `texts`: change or drop them. |
| `VIDEO_COMPOSE_INTERNAL_ERROR` | A compositor invariant failed (an SDK bug); recreating the player may help. |

Video buffer codes (`VideoBufferErrorCode`) reach the preview as they are, in rejections and in the `error` event, so `error.code === 'VIDEO_BUFFER_NOT_FOUND'` works: `VIDEO_BUFFER_NOT_FOUND` (create on a released buffer), `VIDEO_BUFFER_INVALID_STATE`, `VIDEO_CODEC_UNSUPPORTED` (not H.264 / HEVC / VP9; iOS has no system VP9 decoder, so VP9 plays through the bundled FFmpeg decoder), `VIDEO_SW_DECODER_DISABLED` (`software` without `ffmpeg-vsw`), `VIDEO_FRAME_EVICTED` (raise `ringMs` or use `retention: 'session'`), `VIDEO_MEMORY_BUDGET_EXCEEDED`. A bad description from the shared export checks (`VIDEO_INVALID_ARGUMENT`, `AUDIO_MIX_INVALID_PLAN`) rejects as `VIDEO_PREVIEW_INVALID_ARGUMENT`. Any other code is `VIDEO_PREVIEW_INVALID_STATE`, with the original in `error.cause.code`. Clip open and ingest codes: [videobuffer-offline.md — Error codes](videobuffer-offline.md#error-codes).

## Types and constants

```ts
import type {
  VideoPreviewPlayer, // player handle: play/pause/seek/step/volume/loop, getStatus, updateComposition, captureFrame, addListener, destroy
  VideoPreviewPlayerId, // branded player id
  VideoPreviewPlayerOptions, // create options (audio, startAtUs, live, composition, renderer, canvas, texts, …)
  VideoPreviewAudioOption, // { source: 'track'; required? } | { source: 'none' }
  VideoPreviewComposition, // segments, overlays, layers, canvas/fit/crop, looks, audio
  VideoPreviewStatus, // getStatus() / useVideoPreviewStatus: state, positionUs, durationUs, seekableRange, stats, …
  VideoPreviewState, // 'idle' | 'preparing' | 'ready' | 'playing' | 'paused' | 'seeking' | 'buffering' | 'ended' | 'error' | 'destroyed'
  VideoPreviewAudioStatus, // status.audio: playing | muted | off | unavailable | interrupted
  VideoPreviewSeekMode, // 'exact' | 'keyframe' | 'closestKeyframe'
  VideoPreviewSeekResult, // { status: 'completed' | 'clamped' | 'superseded', requestedUs, actualUs }
  VideoPreviewFrameCapture, // captureFrame(): image, size, sourcePtsUs, sourceFrameIndex, outputPtsUs, difference?
  VideoPreviewRendererMode, // 'auto' | 'compositor' | 'platform'
  VideoPreviewRendererStats, // status.stats.renderer
  VideoPreviewRendererDecoder, // one decoder of the renderer: provider, path, source?, tier?
  VideoPreviewSyncStats, // status.stats.sync (compositions)
  VideoPreviewEvent, // union of every event payload
  VideoPreviewEventType, // VideoPreviewEvent['type']
  VideoPreviewEventOf, // payload of one event type
  VideoPreviewErrorCode, // `VideoPreviewError.code` and the `error` event's `code`
  VideoPreviewAudioUnavailableEvent, // audioUnavailable / onAudioUnavailable payload
  VideoPreviewViewProps, // player, resizeMode, androidViewType (+ ViewProps)
} from 'react-native-sherpa-onnx/videopreview';

import {
  VideoPreviewError, // error class (code, message, cause)
} from 'react-native-sherpa-onnx/videopreview';
```

`status.stats`: `framesRendered` (frames shown), `framesDropped` (frames that missed their time), `audioUnderruns`, `avOffsetMs` (how far the picture runs behind, negative, or ahead of the clock, averaged), `renderer`, `sync`.

## See also

- [Pipeline video buffers — offline](videobuffer-offline.md)
- [Pipeline video buffers — live / streaming](videobuffer-streaming.md)
- [Audio mixer](audiomix.md)
- [Codecs and decoder budgets](codecs.md)
- [PCM Player](pcm-player.md)

## Use case examples

<details>
<summary>Scrubber: fast keyframe seeks while dragging, exact on release</summary>

```tsx
const { positionUs, durationUs } = useVideoPreviewProgress(player);

<Slider
  value={positionUs}
  maximumValue={durationUs ?? positionUs}
  onValueChange={(us) => player?.seekTo(us, { mode: 'closestKeyframe' })}
  onSlidingComplete={(us) => player?.seekTo(us)}
/>;
```

Superseded seeks resolve with `status: 'superseded'`; only the last one shows its frame.

</details>

<details>
<summary>Live camera buffer: follow the edge, show when it falls behind</summary>

```ts
const player = await createVideoPreviewPlayer(liveVideo, {
  live: { startAt: 'liveEdge', targetLatencyMs: 500 },
});
player.addListener('liveEdgeResynced', (e) => console.log('caught up after', e.lagMs, 'ms'));
player.addListener('positionEvicted', (e) => console.log('moved to', e.newUs));
await player.play();
```

</details>

<details>
<summary>Check the preview against the export's frame</summary>

```ts
await player.seekTo(1_200_000, { mode: 'exact' });
const still = await renderVideoThumbnails(video, [1_200_000], { maxSide: 0 });
const cap = await player.captureFrame({ compareTo: still.image });
console.log(cap.sourceFrameIndex === still.frames[0].sourceFrameIndex, cap.difference?.psnrDb);
await releasePipelineImageBuffer(cap.image);
await releasePipelineImageBuffer(still.image);
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
