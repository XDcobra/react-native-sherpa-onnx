import type { ViewProps } from 'react-native';
import type { PipelineVideoBufferKind } from '../videobuffer/types';

export type VideoPreviewPlayerId = string & {
  readonly __brand: 'VideoPreviewPlayerId';
};

export type VideoPreviewAudioOption =
  | { source: 'track'; required?: boolean }
  | { source: 'none' };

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
  | 'released';

export type VideoPreviewSeekMode = 'exact' | 'keyframe' | 'closestKeyframe';

/**
 * How a seek ended. A seek command resolves when its frame is shown, or when a
 * newer seek command replaced it. Times are milliseconds with the microseconds
 * kept (`1533.333`), the same on Android and iOS, like every time of the
 * preview's snapshot and events.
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
  requestedMs: number;
  /**
   * Where the preview went: the frame shown (an exact seek shows the frame
   * nearest to the target). `superseded`: where the newer seek goes.
   */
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
    /** Frames shown. */
    framesRendered: number;
    /** Frames that missed their time (Android: released too late; iOS: handed to the display more than a frame late). */
    framesDropped: number;
    /** How often the sound output ran dry while playing (Android: the AudioTrack's count; iOS: it played everything written before the sound's end and nothing new came for 50 ms). */
    audioUnderruns: number;
    /** How far the picture runs behind (negative) or ahead of the clock, averaged. */
    avOffsetMs: number;
  };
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
      /** The live buffer's edge when the event was sent (`null` offline). */
      liveEdgeMs: number | null;
      /** When `positionMs` and `liveEdgeMs` were true (wall clock, `Date.now()` scale). */
      nativeTimestampMs: number;
    }
  | { type: 'firstFrameRendered'; positionMs: number }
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
  | {
      /**
       * A bounded live buffer (`retention: 'none'` or a `maxSeconds` spool)
       * dropped the data under the playhead: the preview moved to the oldest
       * keyframe it still holds and kept playing or stayed paused.
       */
      type: 'positionEvicted';
      /** Where the playhead was. */
      previousMs: number;
      /** The oldest keyframe the buffer still holds. */
      newMs: number;
    }
  | {
      /** A preview following a recording live buffer fell more than `live.maxLatencyMs` behind its edge and jumped back to it. */
      type: 'liveEdgeResync';
      /** How far behind the edge it was. */
      lagMs: number;
      /** The new position: the live edge minus `live.targetLatencyMs`. */
      newMs: number;
    }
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
  /** Where an offline clip (or a finished live buffer) starts, clamped to the clip. Default `0`. */
  startAtMs?: number;
  /** A live buffer that is still recording. */
  live?: {
    /** `'liveEdge'` (default): the edge minus `targetLatencyMs`, following it. `'oldest'`: the oldest frame kept. */
    startAt?: 'liveEdge' | 'oldest';
    /** How far behind the edge it plays while following. Default `1000`. */
    targetLatencyMs?: number;
    /** Lag at which a following preview jumps back to the edge (`liveEdgeResync`). Default `targetLatencyMs + 2000`. */
    maxLatencyMs?: number;
  };
  /** Linear gain `0…1` of the preview's sound. Default `1`. */
  volume?: number;
  muted?: boolean;
  loop?: boolean;
  pauseOnBackground?: boolean;
  progressIntervalMs?: number;
  onAudioUnavailable?: (event: VideoPreviewAudioUnavailableEvent) => void;
  onError?: (error: VideoPreviewError) => void;
}

export interface VideoPreviewPlayer {
  readonly playerId: VideoPreviewPlayerId;
  readonly bufferId: string;
  readonly initialSnapshot: VideoPreviewSnapshot;
  /**
   * Start or resume playback. Resolves without an error and changes nothing when the preview already plays.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_DECODER_BUSY` — the mounted view has no decoder: every display decoder slot its decode policy allows is taken (it attaches by itself when one frees). Without a view the sound plays.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — the preview is not prepared yet or it failed.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RENDER_FAILED` — first-frame or present failed.
   */
  play(): Promise<void>;
  /**
   * Pause playback. Resolves without an error and changes nothing when the preview is not playing.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_NOT_FOUND` — native player id is unknown.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — the preview is not prepared yet or it failed.
   */
  pause(): Promise<void>;
  /**
   * Seek to an absolute position in milliseconds (fractions are kept to the
   * microsecond). Resolves when the frame is shown (`completed` / `clamped`)
   * or a newer seek command replaced this one (`superseded`).
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `positionMs` is not finite.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released (also while the seek ran).
   */
  seekTo(
    positionMs: number,
    options?: { mode?: VideoPreviewSeekMode }
  ): Promise<VideoPreviewSeekResult>;
  /**
   * Seek by a relative delta in milliseconds. `requestedMs` of the result is the
   * target (current position plus `deltaMs`), `actualMs` where it went.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT` — `deltaMs` is not finite.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   */
  seekBy(
    deltaMs: number,
    options?: { mode?: VideoPreviewSeekMode }
  ): Promise<VideoPreviewSeekResult>;
  /**
   * Seek to the live edge (minus target latency) and follow it again.
   * `requestedMs` of the result is the live edge, `actualMs` the edge minus the
   * target latency.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_STATE` — the buffer is not a live buffer.
   * @throws {VideoPreviewError} `VIDEO_PREVIEW_RELEASED` — player was already released.
   */
  seekToLiveEdge(): Promise<VideoPreviewSeekResult>;
  /**
   * Step one frame forward (`1`) or backward (`-1`). The result's `requestedMs`
   * and `actualMs` are the frame it steps to (the current one at the clip's ends).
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
   * Subscribe to a preview event. Never throws.
   */
  addListener<T extends VideoPreviewEventType>(
    type: T,
    listener: (e: VideoPreviewEventOf<T>) => void
  ): () => void;
  /**
   * Destroy the native player and free its resources. Idempotent in JS; typically does not throw.
   */
  destroy(): Promise<void>;
}

export interface VideoPreviewViewProps extends ViewProps {
  player: VideoPreviewPlayer | null;
  resizeMode?: 'contain' | 'cover' | 'stretch';
  androidViewType?: 'surfaceView' | 'textureView';
}
