import type { ViewProps } from 'react-native';
import type {
  PipelineVideoBufferKind,
  VideoBufferErrorCodeValue,
  ExportVideoLayer,
  ExportVideoCanvas,
  ExportVideoFit,
  ExportVideoCrop,
} from '../videobuffer/types';
import type { OfflineImageBufferRef } from '../imagebuffer/types';
import type {
  ExportVideoOverlay,
  ExportVideoSegment,
} from '../videobuffer/types';
import type { AudioMixer, MixPlan } from '../audiomix/types';
import { sdkError } from '../sdkError';

export type VideoPreviewPlayerId = string & {
  readonly __brand: 'VideoPreviewPlayerId';
};

export type VideoPreviewAudioOption =
  | { source: 'track'; required?: boolean }
  | { source: 'none' };

/**
 * What a preview shows and plays instead of the clip as it is: the same
 * description `exportVideo` takes, on the output timeline, so the picture and
 * sound at time t are what an export of it shows at t. Position, duration,
 * seeks, steps, loop and the end are in output time. It needs the compositor
 * (`renderer` `'auto'` or `'compositor'`; `'platform'` is refused, the
 * platform renderer cannot composite) and an offline buffer.
 */
export interface VideoPreviewComposition {
  /**
   * Ranges of the clip and blanks played back to back, as `exportVideo`'s
   * `segments`. Default: the whole clip.
   */
  segments?: ExportVideoSegment[];
  /** Images blended over the picture on the output timeline, as `exportVideo`'s. */
  overlays?: ExportVideoOverlay[];
  /**
   * Videos and images over the segments, as `exportVideo`'s `layers`
   * (and `segments[].source`). Their files are opened for the player's
   * lifetime (until the composition is replaced or the player destroyed). The
   * preview keeps one decoder per video of the composition open:
   * `getMaxConcurrentVideoDecoders` tells how many videos a preview holds.
   */
  layers?: ExportVideoLayer[];
  /**
   * The frame of the picture and how each segment meets it, as
   * `exportVideo`'s. Default: the player's `canvas` / `fit` / `crop`.
   */
  canvas?: ExportVideoCanvas;
  fit?: ExportVideoFit;
  crop?: ExportVideoCrop;
  /**
   * The default colour look of the clip segments (a segment's own
   * `colorOverride` / `lut` wins), as `exportVideo`'s. The preview shows the
   * SDR picture of the export (HDR and Log tone mapped).
   */
  colorOverride?: import('../videobuffer/types').VideoColorOverride;
  lut?: import('../videobuffer/types').VideoLut;
  /**
   * The sound. `{ source: 'track' }` (default): the clip's track cut like the
   * picture. `{ source: 'none' }`: a silent picture. `{ mix }`: a `MixPlan`
   * (the preview makes and owns a mixer for it) or an `AudioMixer` you made,
   * with its time 0 at output time 0; it is cut or padded with silence to the
   * length of the picture, as in the export.
   */
  audio?:
    | { source: 'track' }
    | { source: 'none' }
    | { source?: 'mix'; mix: MixPlan | AudioMixer };
}

/** A/V sync readouts of a composition preview. */
export interface VideoPreviewSyncStats {
  /**
   * Audio minus picture when a frame is handed to the display, from the audio
   * output's own timestamps (ms, + = the sound is ahead). Mean of the last second.
   * Frames after the end of the sound (a picture that runs on) are not measured.
   */
  offsetMs: number;
  /** Largest |offset| in the last second. */
  windowMaxAbsMs: number;
  /** Mean over the whole run, and the largest |offset| seen. */
  meanMs: number;
  maxAbsMs: number;
  /** Slope of the offset over the run (ms per minute): the drift. */
  driftMsPerMin: number;
  /** Frames measured, and the length of one frame (ms). */
  frames: number;
  frameMs: number;
}

/**
 * `buffering`: playing a recording live buffer, the clock reached its newest
 * frame and holds there (the last frame stays, sound paused) until about 300 ms
 * more arrived or the buffer finished; then it plays on.
 */
export type VideoPreviewState =
  | 'idle'
  | 'preparing'
  | 'ready'
  | 'playing'
  | 'paused'
  | 'seeking'
  | 'buffering'
  | 'ended'
  | 'error'
  | 'destroyed';

export type VideoPreviewSeekMode = 'exact' | 'keyframe' | 'closestKeyframe';

/**
 * How a seek ended. A seek command resolves when its frame is shown, or when a
 * newer seek command replaced it. Times are microseconds, the same on Android
 * and iOS, like every time of the preview's status and events.
 */
export interface VideoPreviewSeekResult {
  /**
   * `completed`: the frame is shown. `clamped`: the target was outside the
   * seekable range and the preview went to its nearest end (or the live ring
   * dropped it during the seek). `superseded`: a newer seek command replaced
   * this one before its frame was shown.
   */
  status: 'completed' | 'clamped' | 'superseded';
  /** The position the call asked for (for `seekBy`: the current position plus the delta). */
  requestedUs: number;
  /**
   * Where the preview went: the frame shown (an exact seek shows the frame
   * nearest to the target). `superseded`: where the newer seek goes.
   */
  actualUs: number;
}

export type VideoPreviewAudioUnavailableEvent = {
  type: 'audioUnavailable';
  reason: 'absent' | 'unsupportedCodec' | 'decodeFailed' | 'outputFailed';
  code:
    | 'VIDEO_NO_AUDIO_TRACK'
    | 'VIDEO_AUDIO_CODEC_UNSUPPORTED'
    | 'VIDEO_AUDIO_DECODE_FAILED'
    | 'VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED';
  message: string;
  codec: string | null;
  atUs: number;
  videoContinues: true;
};

/**
 * The preview's sound. `unavailable`: there is none to play (no track, an
 * unsupported codec) or it went away while the preview ran (the decoder could
 * not open the track, the output failed); the picture goes on.
 */
export type VideoPreviewAudioStatus =
  | { status: 'playing'; codec: string; sampleRate: number; channels: number }
  | { status: 'muted'; codec: string; sampleRate: number; channels: number }
  | { status: 'off' }
  | {
      status: 'unavailable';
      reason: VideoPreviewAudioUnavailableEvent['reason'];
      code: VideoPreviewAudioUnavailableEvent['code'];
      codec: string | null;
    }
  | { status: 'interrupted'; reason: 'focusLoss' | 'sessionInterruption' };

/** What `getStatus()` reads. Times (`…Us`) are microseconds on the preview's timeline. */
export interface VideoPreviewStatus {
  playerId: VideoPreviewPlayerId;
  bufferId: string;
  bufferKind: PipelineVideoBufferKind;
  state: VideoPreviewState;
  positionUs: number;
  durationUs: number | null;
  seekableRange: { startUs: number; endUs: number };
  liveEdgeUs: number | null;
  atLiveEdge: boolean;
  playbackRate: 1;
  videoAttached: boolean;
  audio: VideoPreviewAudioStatus;
  stats: {
    /** Frames shown. */
    framesRendered: number;
    /** Frames that missed their time (Android: released too late; iOS: handed to the display more than a frame late). */
    framesDropped: number;
    /** How often the sound output ran dry while playing (Android: the AudioTrack's count; iOS: it played everything written before the sound's end and nothing new came for 50 ms). */
    audioUnderruns: number;
    /** How far the picture runs behind (negative) or ahead of the clock, averaged. */
    avOffsetMs: number;
    /** The renderer in use and its readouts; null before a view attached. */
    renderer: VideoPreviewRendererStats | null;
    /** Compositions: A/V offset and drift; null before a frame was shown. */
    sync: VideoPreviewSyncStats | null;
  };
  /**
   * The size of the picture the preview shows, in pixels: the canvas
   * (`canvas` option) or the clip's upright size (rotation applied). `null`
   * while unknown (a live buffer before its first frame). The view lays itself
   * out at this aspect.
   */
  videoSize: { width: number; height: number } | null;
  /** Present when the preview plays a composition. */
  composition: {
    durationUs: number;
    frames: number;
    fps: number;
    pieces: number;
    overlays: number;
    audio: 'track' | 'none' | 'mix';
  } | null;
}

export type VideoPreviewEvent =
  | {
      type: 'stateChanged';
      state: VideoPreviewState;
      previousState: VideoPreviewState;
      positionUs: number;
    }
  | {
      type: 'progress';
      positionUs: number;
      seekableRange: { startUs: number; endUs: number };
      /** The live buffer's edge when the event was sent (`null` offline). */
      liveEdgeUs: number | null;
      /** When `positionUs` and `liveEdgeUs` were true (wall clock, `Date.now()` scale). */
      nativeTimestampMs: number;
    }
  | { type: 'firstFrameRendered'; positionUs: number }
  | { type: 'videoSizeChanged'; width: number; height: number }
  | {
      type: 'seekCompleted';
      result: VideoPreviewSeekResult;
      mode: VideoPreviewSeekMode;
    }
  | {
      type: 'seekClamped';
      requestedUs: number;
      actualUs: number;
      reason: 'beforeStart' | 'afterLiveEdge';
    }
  | {
      /**
       * A bounded live buffer (`retention: 'none'` or a `maxDuration` spool)
       * dropped the data under the playhead: the preview moved to the oldest
       * keyframe it still holds and kept playing or stayed paused.
       */
      type: 'positionEvicted';
      /** Where the playhead was. */
      previousUs: number;
      /** The oldest keyframe the buffer still holds. */
      newUs: number;
    }
  | {
      /** A preview following a recording live buffer fell more than `live.maxLatencyMs` behind its edge and jumped back to it. */
      type: 'liveEdgeResynced';
      /** How far behind the edge it was (ms, compared with `live.maxLatencyMs`). */
      lagMs: number;
      /** The new position: the live edge minus `live.targetLatencyMs`. */
      newUs: number;
    }
  | VideoPreviewAudioUnavailableEvent
  | { type: 'audioInterrupted'; reason: 'focusLoss' | 'sessionInterruption' }
  | { type: 'ended' }
  | { type: 'error'; code: VideoPreviewErrorCodeValue; message: string };

export type VideoPreviewEventType = VideoPreviewEvent['type'];
export type VideoPreviewEventOf<T extends VideoPreviewEventType> = Extract<
  VideoPreviewEvent,
  { type: T }
>;

export const VideoPreviewErrorCode = {
  VIDEO_PREVIEW_NOT_FOUND: 'VIDEO_PREVIEW_NOT_FOUND',
  VIDEO_PREVIEW_DESTROYED: 'VIDEO_PREVIEW_DESTROYED',
  VIDEO_PREVIEW_INVALID_STATE: 'VIDEO_PREVIEW_INVALID_STATE',
  VIDEO_PREVIEW_INVALID_ARGUMENT: 'VIDEO_PREVIEW_INVALID_ARGUMENT',
  VIDEO_PREVIEW_DECODER_BUSY: 'VIDEO_PREVIEW_DECODER_BUSY',
  VIDEO_PREVIEW_RENDER_FAILED: 'VIDEO_PREVIEW_RENDER_FAILED',
  VIDEO_PREVIEW_AUDIO_UNSUPPORTED: 'VIDEO_PREVIEW_AUDIO_UNSUPPORTED',
  VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED: 'VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED',
  VIDEO_NO_AUDIO_TRACK: 'VIDEO_NO_AUDIO_TRACK',
  VIDEO_AUDIO_CODEC_UNSUPPORTED: 'VIDEO_AUDIO_CODEC_UNSUPPORTED',
  VIDEO_AUDIO_DECODE_FAILED: 'VIDEO_AUDIO_DECODE_FAILED',
  /** A composition decodes more videos at once than the device can (`getMaxConcurrentVideoDecoders`). */
  VIDEO_DECODER_BUDGET_EXCEEDED: 'VIDEO_DECODER_BUDGET_EXCEEDED',
  /** A composition (or `renderer: 'compositor'`) needs the GPU compositor and there is none. */
  VIDEO_GPU_UNAVAILABLE: 'VIDEO_GPU_UNAVAILABLE',
  /** A source of the composition (a layer image, a video) has no usable decoder on this device. */
  VIDEO_DECODER_UNAVAILABLE: 'VIDEO_DECODER_UNAVAILABLE',
  /** The platform text engine is missing or failed on one of the `texts`: change or drop them. */
  VIDEO_COMPOSE_TEXT_FAILED: 'VIDEO_COMPOSE_TEXT_FAILED',
  /** A compositor pipeline invariant failed (an SDK bug); recreating the player may help. */
  VIDEO_COMPOSE_INTERNAL_ERROR: 'VIDEO_COMPOSE_INTERNAL_ERROR',
} as const;

export type VideoPreviewErrorCode =
  (typeof VideoPreviewErrorCode)[keyof typeof VideoPreviewErrorCode];

/**
 * What `VideoPreviewError.code` and the `error` event carry: a preview code, or
 * a video buffer code (`VideoBufferErrorCode`: `VIDEO_BUFFER_NOT_FOUND`,
 * `VIDEO_CODEC_UNSUPPORTED`, `VIDEO_FRAME_EVICTED`, ...) that reached the preview
 * from the buffer.
 */
export type VideoPreviewErrorCodeValue =
  | VideoPreviewErrorCode
  | VideoBufferErrorCodeValue;

export class VideoPreviewError extends Error {
  readonly code: VideoPreviewErrorCodeValue;
  readonly cause?: unknown;
  constructor(
    code: VideoPreviewErrorCodeValue,
    message: string,
    cause?: unknown
  ) {
    // `CODE: detail`, like every coded error (the prefix is not added twice).
    super(sdkError(code, message).message);
    this.name = 'VideoPreviewError';
    this.code = code;
    this.cause = cause;
  }
}

export interface VideoPreviewPlayerOptions {
  decodePolicy?: import('../codec/types').CodecPolicy;
  audio?: VideoPreviewAudioOption;
  /** Where an offline clip (or a finished live buffer) starts, µs on the preview's timeline, clamped to the clip. Default `0`. */
  startAtUs?: number;
  /** A live buffer that is still recording. */
  live?: {
    /** `'liveEdge'` (default): the edge minus `targetLatencyMs`, following it. `'oldest'`: the oldest frame kept. */
    startAt?: 'liveEdge' | 'oldest';
    /** How far behind the edge it plays while following. Default `1000`. */
    targetLatencyMs?: number;
    /** Lag at which a following preview jumps back to the edge (`liveEdgeResynced`). Default `targetLatencyMs + 2000`. */
    maxLatencyMs?: number;
  };
  /** Linear gain `0…1` of the preview's sound. Default `1`. */
  volume?: number;
  muted?: boolean;
  loop?: boolean;
  /**
   * Play a composition (segments, blanks, overlays, sound) instead of the clip.
   * See `VideoPreviewComposition`; change it while playing with
   * `player.updateComposition`.
   */
  composition?: VideoPreviewComposition;
  pauseOnBackground?: boolean;
  progressIntervalMs?: number;
  /**
   * Which renderer draws the picture:
   * - `'platform'`: the decoder straight into the platform's video layer
   *   (Android: MediaCodec into the view's surface, FFmpeg frames as the
   *   fallback; iOS: VideoToolbox into an `AVSampleBufferDisplayLayer`). A plain
   *   display with the widest decoder support (hardware and software) and the
   *   lowest cost; no compositor features.
   * - `'compositor'`: the GPU compositor, the same picture `exportVideo` makes
   *   (rotation, `exportVideoFrame`'s frame rule). Android: GLES into the
   *   view's surface; iOS: Metal into a `CAMetalLayer`. Needed for a
   *   `composition`, `texts`, `canvas` / `fit` / `crop`, HDR and `captureFrame`.
   * - `'auto'` (default): `'platform'`, unless the player is created with
   *   something only the compositor does: a `composition`, `texts`, `canvas` /
   *   `fit` / `crop`, `dynamicRange: 'keepHdr'`, an HDR / Log clip (shown tone
   *   mapped), or on Android a mirrored clip. Then `'compositor'`. If the compositor cannot start on this
   *   GPU the view falls back to the platform renderer.
   */
  renderer?: VideoPreviewRendererMode;
  /**
   * `'sdr'` (default) shows an HDR / Log clip as the export's SDR
   * picture (tone mapped on the compositor). `'keepHdr'` shows it as HDR where
   * the display and the surface can (iOS 16+ on an EDR screen: an EDR
   * `CAMetalLayer` in BT.2100 HLG or PQ); everywhere else, and on Android for
   * now, it stays SDR. `getStatus().stats.renderer.dynamicRange` reports the result and
   * `dynamicRangeReason` why.
   */
  dynamicRange?: 'sdr' | 'keepHdr';
  /**
   * The picture's frame, as for `exportVideo`: the preview shows the
   * clip on this canvas with `fit` and `crop`, exactly what an export of the
   * same options shows. A framed preview needs the compositor: `'auto'`
   * resolves to it, `'platform'` is rejected.
   */
  canvas?: import('../videobuffer/types').ExportVideoCanvas;
  fit?: import('../videobuffer/types').ExportVideoFit;
  crop?: import('../videobuffer/types').ExportVideoCrop;
  /**
   * The size of the picture changed or became known: the canvas, or the
   * clip's upright size. Called with the initial size right after the
   * player is created, and again from native code when it changes.
   */
  onVideoSizeChanged?: (size: { width: number; height: number }) => void;
  /**
   * Texts and captions drawn over the picture, the same description and
   * the same native text engine as `exportVideo({ texts })`, so the preview
   * shows what the export burns in. Times are on the clip's own timeline (0 =
   * its first frame), or with a `composition` on its output timeline. Only the compositor draws them: `'auto'` then means the
   * compositor, `'platform'` is rejected. `style.fontFile` must be
   * `{ kind: 'fs', path }` here.
   */
  texts?: import('../videobuffer/texts').VideoText[];
  onAudioUnavailable?: (event: VideoPreviewAudioUnavailableEvent) => void;
  onError?: (error: VideoPreviewError) => void;
}

export type VideoPreviewRendererMode = 'auto' | 'compositor' | 'platform';

/** One decoder the renderer uses, and how its frames reach the GPU. */
export interface VideoPreviewRendererDecoder {
  provider: string;
  /** `'surface-texture'`, `'yuv-target'`, `'pixel-buffer'`, `'upload'`; `'surface'` for the platform MediaCodec renderer. */
  path: string;
  /** The composition source it decodes (0 = the clip; a layer or a segment of another video). */
  source?: number;
  /** `'hardware'` or `'software'`, as the decoder budget opened it (further sources). */
  tier?: string;
}

/** Readouts of the renderer in use (`status.stats.renderer`). */
export interface VideoPreviewRendererStats {
  /** The renderer in use. */
  kind: 'compositor' | 'platform';
  /** The option asked for. */
  requested: VideoPreviewRendererMode;
  /** Frames shown per second over the last second of playback. */
  fps: number;
  /** Frames presented (compositor) or released to the surface (platform) since the renderer started. */
  framesPresented: number;
  /** Decoded frames dropped because they were late. */
  framesDropped: number;
  /** Compositor only: decoded frames before an exact seek's target (never meant to be shown). */
  prerollSkipped: number;
  /** Compositor only: GPU time per frame (submission to completion), ms. */
  gpuMsPerFrame: number | null;
  /** Compositor only: render-thread time per frame (bind, record, present), ms. */
  renderMsPerFrame: number | null;
  /** Compositor only: of that, binding the decoded frame (latch or upload), ms. */
  bindMsPerFrame: number | null;
  /** Compositor only: the GPU (`'gles3 <GL renderer>'`, `'metal <GPU name>'`). */
  gpu: string | null;
  decoders: VideoPreviewRendererDecoder[];
  /** Compositor only: the picture's size (the export's output size) and the view's. */
  canvas: { width: number; height: number } | null;
  view: { width: number; height: number } | null;
  /** The decoder was switched once to software after the first one failed. */
  fellBack: boolean;
  /** What the preview shows (`'sdr'`, or `'hlg'` / `'pq'` on an HDR display). */
  dynamicRange: 'sdr' | 'hlg' | 'pq';
  /** Why (`'the clip is SDR'`, `'HDR display'`, `'platform renderer'`, ...). */
  dynamicRangeReason: string;
}

/** What the preview shows now, read back (`player.captureFrame`). */
export interface VideoPreviewFrameCapture {
  /** A new offline image buffer (one frame, RGB): the picture the compositor presented last. Release it when done. */
  image: OfflineImageBufferRef;
  width: number;
  height: number;
  /**
   * Presentation time and index of the clip's frame it shows (in a composition:
   * the source frame of that output frame); -1 for a blank or a frame of
   * another source.
   */
  sourcePtsUs: number;
  sourceFrameIndex: number;
  /** Its time on the preview's timeline: a composition's output time (the clip's pts without one). */
  outputPtsUs: number;
  /** With `compareTo`: the difference to that image (same size), per RGB channel. */
  difference?: { psnrDb: number; maxError: number; meanError: number };
}

export interface VideoPreviewPlayer {
  readonly playerId: VideoPreviewPlayerId;
  readonly bufferId: string;
  readonly initialStatus: VideoPreviewStatus;
  /**
   * Start or resume playback. Resolves without an error and changes nothing when the preview already plays.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DECODER_BUSY` — the mounted view has no decoder: every display decoder slot its decode policy allows is taken (it attaches by itself when one frees). Without a view the sound plays.
   * @throws {VideoPreviewError} `VIDEO_DECODER_UNAVAILABLE` — no decoder can show the clip for its decode policy (for example `hardware` with a stream no hardware decoder takes); the preview is in `error`.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — the preview is not prepared yet or it failed.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RENDER_FAILED` — first-frame or present failed.
   */
  play(): Promise<void>;
  /**
   * Pause playback. Resolves without an error and changes nothing when the preview is not playing.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_NOT_FOUND` — native player id is unknown.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — the preview is not prepared yet or it failed.
   */
  pause(): Promise<void>;
  /**
   * Seek to an absolute position on the preview's timeline, in microseconds.
   * Resolves when the frame is shown (`completed` / `clamped`) or a newer
   * seek command replaced this one (`superseded`).
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `positionUs` is not finite.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed (also while the seek ran).
   */
  seekTo(
    positionUs: number,
    options?: { mode?: VideoPreviewSeekMode }
  ): Promise<VideoPreviewSeekResult>;
  /**
   * Seek by a relative delta, in microseconds. `requestedUs` of the result is
   * the target (current position plus `deltaUs`), `actualUs` where it went.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `deltaUs` is not finite.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   */
  seekBy(
    deltaUs: number,
    options?: { mode?: VideoPreviewSeekMode }
  ): Promise<VideoPreviewSeekResult>;
  /**
   * Seek to the live edge (minus target latency) and follow it again.
   * `requestedUs` of the result is the live edge, `actualUs` the edge minus the
   * target latency.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — the buffer is not a live buffer.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   */
  seekToLiveEdge(): Promise<VideoPreviewSeekResult>;
  /**
   * Step one frame forward (`1`) or backward (`-1`). The result's `requestedUs`
   * and `actualUs` are the frame it steps to (the current one at the clip's ends).
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `direction` is not `1` or `-1`.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   */
  stepFrame(direction: 1 | -1): Promise<VideoPreviewSeekResult>;
  /**
   * Set playback volume in `[0, 1]`.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `volume` is outside `[0, 1]` or not finite.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   */
  setVolume(volume: number): Promise<void>;
  /**
   * Mute or unmute preview audio.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_NOT_FOUND` — native player id is unknown.
   */
  setMuted(muted: boolean): Promise<void>;
  /**
   * Enable or disable looping.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_NOT_FOUND` — native player id is unknown.
   */
  setLoop(loop: boolean): Promise<void>;
  /**
   * Read the player's current status.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_NOT_FOUND` — native player id is unknown.
   */
  getStatus(): Promise<VideoPreviewStatus>;
  /**
   * Replace the composition while the preview runs. Overlay changes do not
   * touch the feeds; changed frames restart the picture at the same output
   * time (the sound is swapped live: a mix plan through `updatePlan`, never a
   * flush). Resolves with the new status. An update while the view's
   * compositor still starts waits for it; a refused update changes nothing.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — malformed composition, or the player was made without one.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — the view's compositor failed to start, or the view went meanwhile.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   */
  updateComposition(
    composition: VideoPreviewComposition
  ): Promise<VideoPreviewStatus>;
  /**
   * Read back the picture the compositor presented last (its canvas: the
   * export's picture of that frame, at the export's size) into a new offline
   * image buffer. With `compareTo` (an image of the same size, e.g. from
   * `exportVideoFrame`'s composited still) the difference is measured
   * natively. Compositor renderer only.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — no view, a `'platform'` renderer (create the player with `renderer: 'compositor'`), or no frame shown yet.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `compareTo` is not an image of the same size.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DESTROYED` — player was already destroyed.
   */
  captureFrame(options?: {
    compareTo?: OfflineImageBufferRef;
  }): Promise<VideoPreviewFrameCapture>;
  /**
   * Subscribe to a preview event. Never throws.
   */
  addListener<T extends VideoPreviewEventType>(
    type: T,
    listener: (e: VideoPreviewEventOf<T>) => void
  ): () => void;
  /**
   * Stop playback and free the native player (and a mixer it made for a
   * composition). Idempotent in JS; typically does not throw.
   */
  destroy(): Promise<void>;
}

export interface VideoPreviewViewProps extends ViewProps {
  player: VideoPreviewPlayer | null;
  resizeMode?: 'contain' | 'cover' | 'stretch';
  /**
   * Android: the view the picture goes to. `'surfaceView'` (default) is its
   * own layer that the display composes. `'textureView'` takes rotation,
   * rounded corners, fades and views drawn under it, but the app redraws its
   * window for every video frame (about 1.4 to 1.5 times the CPU of the
   * SurfaceView). iOS ignores it.
   */
  androidViewType?: 'surfaceView' | 'textureView';
}
