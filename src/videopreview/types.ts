import type { ViewProps } from 'react-native';
import type { PipelineVideoBufferKind } from '../videobuffer/types';
import type { OfflineImageBufferRef } from '../imagebuffer/types';

export type VideoPreviewPlayerId = string & {
  readonly __brand: 'VideoPreviewPlayerId';
};

export type VideoPreviewAudioOption =
  | { source: 'track'; required?: boolean }
  | { source: 'none' };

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
  | 'released';

export type VideoPreviewSeekMode = 'exact' | 'keyframe' | 'closestKeyframe';

export interface VideoPreviewSeekResult {
  status: 'completed' | 'clamped' | 'superseded';
  requestedMs: number;
  actualMs: number;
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
  atMs: number;
  videoContinues: true;
};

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

export interface VideoPreviewSnapshot {
  playerId: VideoPreviewPlayerId;
  bufferId: string;
  bufferKind: PipelineVideoBufferKind;
  state: VideoPreviewState;
  positionMs: number;
  durationMs: number | null;
  seekableRange: { startMs: number; endMs: number };
  liveEdgeMs: number | null;
  atLiveEdge: boolean;
  playbackRate: 1;
  videoAttached: boolean;
  audio: VideoPreviewAudioStatus;
  stats: {
    framesRendered: number;
    framesDropped: number;
    audioUnderruns: number;
    avOffsetMs: number;
    /** The renderer in use and its readouts; null before a view attached. */
    renderer: VideoPreviewRendererStats | null;
  };
  /**
   * The size of the picture the preview shows, in pixels: the canvas
   * (`canvas` option) or the clip's upright size (rotation applied). `null`
   * while unknown (a live buffer before its first frame). The view lays itself
   * out at this aspect.
   */
  videoSize: { width: number; height: number } | null;
}

export type VideoPreviewEvent =
  | {
      type: 'stateChanged';
      state: VideoPreviewState;
      previousState: VideoPreviewState;
      positionMs: number;
    }
  | {
      type: 'progress';
      positionMs: number;
      seekableRange: { startMs: number; endMs: number };
      liveEdgeMs: number | null;
      nativeTimestampMs: number;
    }
  | { type: 'firstFrameRendered'; positionMs: number }
  | { type: 'videoSize'; width: number; height: number }
  | {
      type: 'seekCompleted';
      result: VideoPreviewSeekResult;
      mode: VideoPreviewSeekMode;
    }
  | {
      type: 'seekClamped';
      requestedMs: number;
      actualMs: number;
      reason: 'beforeStart' | 'afterLiveEdge';
    }
  | { type: 'positionEvicted'; previousMs: number; newMs: number }
  | { type: 'liveEdgeResync'; lagMs: number; newMs: number }
  | VideoPreviewAudioUnavailableEvent
  | { type: 'audioInterrupted'; reason: 'focusLoss' | 'sessionInterruption' }
  | { type: 'ended' }
  | { type: 'error'; code: VideoPreviewErrorCode; message: string };

export type VideoPreviewEventType = VideoPreviewEvent['type'];
export type VideoPreviewEventOf<T extends VideoPreviewEventType> = Extract<
  VideoPreviewEvent,
  { type: T }
>;

export const VideoPreviewErrorCode = {
  VIDEO_PREVIEW_NOT_FOUND: 'VIDEO_PREVIEW_NOT_FOUND',
  VIDEO_PREVIEW_RELEASED: 'VIDEO_PREVIEW_RELEASED',
  VIDEO_PREVIEW_INVALID_STATE: 'VIDEO_PREVIEW_INVALID_STATE',
  VIDEO_PREVIEW_INVALID_ARGUMENT: 'VIDEO_PREVIEW_INVALID_ARGUMENT',
  VIDEO_PREVIEW_DECODER_BUSY: 'VIDEO_PREVIEW_DECODER_BUSY',
  VIDEO_PREVIEW_RENDER_FAILED: 'VIDEO_PREVIEW_RENDER_FAILED',
  VIDEO_PREVIEW_AUDIO_UNSUPPORTED: 'VIDEO_PREVIEW_AUDIO_UNSUPPORTED',
  VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED: 'VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED',
  VIDEO_NO_AUDIO_TRACK: 'VIDEO_NO_AUDIO_TRACK',
  VIDEO_AUDIO_CODEC_UNSUPPORTED: 'VIDEO_AUDIO_CODEC_UNSUPPORTED',
  VIDEO_AUDIO_DECODE_FAILED: 'VIDEO_AUDIO_DECODE_FAILED',
} as const;

export type VideoPreviewErrorCode =
  (typeof VideoPreviewErrorCode)[keyof typeof VideoPreviewErrorCode];

export class VideoPreviewError extends Error {
  readonly code: VideoPreviewErrorCode;
  readonly cause?: unknown;
  constructor(code: VideoPreviewErrorCode, message: string, cause?: unknown) {
    super(message);
    this.name = 'VideoPreviewError';
    this.code = code;
    this.cause = cause;
  }
}

export interface VideoPreviewPlayerOptions {
  decodePolicy?: import('../codec/types').CodecPolicy;
  audio?: VideoPreviewAudioOption;
  startAtMs?: number;
  live?: {
    startAt?: 'liveEdge' | 'oldest';
    targetLatencyMs?: number;
    maxLatencyMs?: number;
  };
  volume?: number;
  muted?: boolean;
  loop?: boolean;
  pauseOnBackground?: boolean;
  progressIntervalMs?: number;
  /**
   * Which renderer draws the picture:
   * - `'compositor'`: the GPU compositor, the same picture `exportVideo` makes
   *   (rotation, `exportVideoFrame`'s frame rule). Android: GLES into the
   *   view's surface; iOS: Metal into a `CAMetalLayer`.
   * - `'legacy'`: the renderers from before the compositor (Android: decoder
   *   straight to the surface, or FFmpeg frames; iOS: `AVSampleBufferDisplayLayer`).
   * - `'auto'` (default): the compositor on iOS, and on Android for streams a
   *   hardware decoder takes; the legacy renderer otherwise, and whenever the
   *   compositor cannot start on this GPU.
   */
  renderer?: VideoPreviewRendererMode;
  /**
   * The picture's frame, as for `exportVideo` (E23): the preview shows the
   * clip on this canvas with `fit` and `crop`, exactly what an export of the
   * same options shows. A framed preview needs the compositor: `'auto'`
   * resolves to it, `'legacy'` is rejected.
   */
  canvas?: import('../videobuffer/types').ExportVideoCanvas;
  fit?: import('../videobuffer/types').ExportVideoFit;
  crop?: import('../videobuffer/types').ExportVideoCrop;
  /**
   * The size of the picture changed or became known: the canvas, or the
   * clip's upright size (E23). Called with the initial size right after the
   * player is created, and again from native code when it changes.
   */
  onVideoSize?: (size: { width: number; height: number }) => void;
  /**
   * Texts and captions drawn over the picture (E26), the same description and
   * the same native text engine as `exportVideo({ texts })`, so the preview
   * shows what the export burns in. Times are on the clip's own timeline (0 =
   * its first frame). Only the compositor draws them: `'auto'` then means the
   * compositor, `'legacy'` is rejected. `style.fontFile` must be
   * `{ kind: 'fs', path }` here.
   */
  texts?: import('../videobuffer/texts').VideoText[];
  onAudioUnavailable?: (event: VideoPreviewAudioUnavailableEvent) => void;
  onError?: (error: VideoPreviewError) => void;
}

export type VideoPreviewRendererMode = 'auto' | 'compositor' | 'legacy';

/** One decoder the renderer uses, and how its frames reach the GPU. */
export interface VideoPreviewRendererDecoder {
  provider: string;
  /** `'surface-texture'`, `'yuv-target'`, `'pixel-buffer'`, `'upload'`; `'surface'` for the legacy MediaCodec renderer. */
  path: string;
}

/** Readouts of the renderer in use (`snapshot.stats.renderer`). */
export interface VideoPreviewRendererStats {
  /** The renderer in use. */
  kind: 'compositor' | 'legacy';
  /** The option asked for. */
  requested: VideoPreviewRendererMode;
  /** Frames shown per second over the last second of playback. */
  fps: number;
  /** Frames presented (compositor) or released to the surface (legacy) since the renderer started. */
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
  /** Compositor only: the GPU (`'gles3 Mali-G57'`, `'metal Apple M4'`). */
  gpu: string | null;
  decoders: VideoPreviewRendererDecoder[];
  /** Compositor only: the picture's size (the export's output size) and the view's. */
  canvas: { width: number; height: number } | null;
  view: { width: number; height: number } | null;
  /** The decoder was switched once to software after the first one failed. */
  fellBack: boolean;
}

/** What the preview shows now, read back (`player.captureFrame`). */
export interface VideoPreviewFrameCapture {
  /** A new offline image buffer (one frame, RGB): the picture the compositor presented last. Release it when done. */
  image: OfflineImageBufferRef;
  width: number;
  height: number;
  /** Presentation time and index of the source frame it shows. */
  sourcePtsMs: number;
  sourceFrameIndex: number;
  /** With `compareTo`: the difference to that image (same size), per RGB channel. */
  difference?: { psnrDb: number; maxError: number; meanError: number };
}

export interface VideoPreviewPlayer {
  readonly playerId: VideoPreviewPlayerId;
  readonly bufferId: string;
  readonly initialSnapshot: VideoPreviewSnapshot;
  /**
   * Start or resume playback.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DECODER_BUSY` — display decode slot is full.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — play is not legal in the current state.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RENDER_FAILED` — first-frame or present failed.
   */
  play(): Promise<void>;
  /**
   * Pause playback.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_NOT_FOUND` — native player id is unknown.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — pause is not legal in the current state.
   */
  pause(): Promise<void>;
  /**
   * Seek to an absolute position in milliseconds.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `positionMs` is not finite.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   */
  seekTo(
    positionMs: number,
    options?: { mode?: VideoPreviewSeekMode }
  ): Promise<VideoPreviewSeekResult>;
  /**
   * Seek by a relative delta in milliseconds.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `deltaMs` is not finite.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   */
  seekBy(
    deltaMs: number,
    options?: { mode?: VideoPreviewSeekMode }
  ): Promise<VideoPreviewSeekResult>;
  /**
   * Seek to the live edge (minus target latency).
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — seek target is not usable.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   */
  seekToLiveEdge(): Promise<VideoPreviewSeekResult>;
  /**
   * Step one frame forward (`1`) or backward (`-1`).
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `direction` is not `1` or `-1`.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   */
  stepFrame(direction: 1 | -1): Promise<VideoPreviewSeekResult>;
  /**
   * Set playback volume in `[0, 1]`.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `volume` is outside `[0, 1]` or not finite.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   */
  setVolume(volume: number): Promise<void>;
  /**
   * Mute or unmute preview audio.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_NOT_FOUND` — native player id is unknown.
   */
  setMuted(muted: boolean): Promise<void>;
  /**
   * Enable or disable looping.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_NOT_FOUND` — native player id is unknown.
   */
  setLoop(loop: boolean): Promise<void>;
  /**
   * Read the current player snapshot.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_NOT_FOUND` — native player id is unknown.
   */
  getSnapshot(): Promise<VideoPreviewSnapshot>;
  /**
   * Read back the picture the compositor presented last (its canvas: the
   * export's picture of that frame, at the export's size) into a new offline
   * image buffer. With `compareTo` (an image of the same size, e.g. from
   * `exportVideoFrame`'s composited still) the difference is measured
   * natively. Compositor renderer only.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — no view, the legacy renderer, or no frame shown yet.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `compareTo` is not an image of the same size.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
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
   * Release native player resources. Idempotent in JS; typically does not throw.
   */
  release(): Promise<void>;
}

export interface VideoPreviewViewProps extends ViewProps {
  player: VideoPreviewPlayer | null;
  resizeMode?: 'contain' | 'cover' | 'stretch';
  androidViewType?: 'surfaceView' | 'textureView';
}
