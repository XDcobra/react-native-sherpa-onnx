import type {
  OfflineAudioBufferRef,
  LiveAudioBufferRef,
  OfflineBufferHandle,
  LiveBufferHandle,
} from '../audiobuffer/types';

/** Reference or handle to an audio buffer (offline or live). */
export type PcmPlayerAudioBuffer =
  | OfflineAudioBufferRef
  | LiveAudioBufferRef
  | OfflineBufferHandle
  | LiveBufferHandle
  | string;

/** Event payload emitted when playback reaches end-of-stream. */
export interface PcmPlayerEndedEvent {
  playerId: string;
  bufferId: string;
}

/** Native playhead push while the player is actively playing. */
export interface PcmPlayerPositionEvent {
  playerId: string;
  bufferId: string;
  /** Playback position, microseconds from the start of the buffer. */
  positionUs: number;
}

/** What `getStatus()` reads. */
export interface PcmPlayerStatus {
  playerId: string;
  bufferId: string;
  /** `paused` also before the first play; `ended` once the end of the buffer was played. */
  state: 'playing' | 'paused' | 'ended';
  /** Playback position, microseconds from the start of the buffer. */
  positionUs: number;
}

/** Options for creating a pipeline-based PCM player. */
export interface PcmPlayerOptions {
  /** Optional volume scale [0, 1]. Default: 1.0. */
  volume?: number;
  /**
   * Start position in microseconds. Default: start of the buffer.
   * The player seeks here before any audio is played, so nothing before
   * this position is heard. Offline buffers clamp to the buffer's length;
   * live buffers clamp to the currently retained ring window.
   * Must be a finite number `>= 0`.
   */
  startAtUs?: number;
  /**
   * Start playing as soon as the player is created. Default: `true`.
   * With `false` the player is created paused at `startAtUs`; call
   * `resume()` to start it. No `onPosition` events fire until then.
   */
  autoplay?: boolean;
  /** Callback fired when playback reaches end-of-stream. Fires once per playback run. */
  onEnded?: (event: PcmPlayerEndedEvent) => void;
  /**
   * Native playhead updates while playing (no JS polling).
   * Emitted from the native PCM session on a ~50ms cadence while PLAYING.
   */
  onPosition?: (event: PcmPlayerPositionEvent) => void;
}

/** Pipeline audio buffer player session. */
export interface PcmPlayer {
  /** Unique player session ID (generated at creation). */
  readonly playerId: string;

  /**
   * Pause playback. Buffered samples are retained — resume() continues from current position.
   * The position stays the same while paused. Resolves without an error when already paused.
   * @throws {Error} `PCM_PLAYER_NOT_FOUND` — player id is unknown.
   * @throws {Error} `PCM_PLAYER_DESTROYED` — player was already destroyed.
   * @throws {Error} `PCM_PLAYER_FAILED` — native pause failed.
   * @throws {Error} `AUDIO_BUFFER_SOURCE_MODIFIED` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `PCM_PLAYER_OUT_OF_MEMORY` — after the player failed (it stays registered and rejects with its error until destroy()).
   */
  pause(): Promise<void>;

  /**
   * Resume paused playback. Resolves without an error and changes nothing when the player already plays.
   * @throws {Error} `PCM_PLAYER_NOT_FOUND` — player id is unknown.
   * @throws {Error} `PCM_PLAYER_DESTROYED` — player was already destroyed.
   * @throws {Error} `PCM_PLAYER_FAILED` — native resume failed.
   * @throws {Error} `AUDIO_BUFFER_SOURCE_MODIFIED` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `PCM_PLAYER_OUT_OF_MEMORY` — after the player failed (it stays registered and rejects with its error until destroy()).
   */
  resume(): Promise<void>;

  /**
   * Seek to a position in microseconds.
   * - Offline buffers: clamps to the buffer's length.
   * - Live buffers (recording): rejects with PCM_PLAYER_SEEK_OUT_OF_RANGE if outside available ring window.
   * - Live buffers (finished): seeks within available data.
   * Preserves pause/play intent (seek while paused stays paused).
   * @throws {Error} `PCM_PLAYER_INVALID_CONFIG` — `positionUs` is not a finite number.
   * @throws {Error} `PCM_PLAYER_SEEK_OUT_OF_RANGE` — live seek is outside the available ring window.
   * @throws {Error} `PCM_PLAYER_NOT_FOUND` — player id is unknown.
   * @throws {Error} `PCM_PLAYER_DESTROYED` — player was already destroyed.
   * @throws {Error} `PCM_PLAYER_FAILED` — native seek failed.
   * @throws {Error} `AUDIO_BUFFER_SOURCE_MODIFIED` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `PCM_PLAYER_OUT_OF_MEMORY` — after the player failed (it stays registered and rejects with its error until destroy()).
   */
  seekTo(positionUs: number): Promise<void>;

  /**
   * Play from the beginning (live buffer: the oldest retained sample), whatever the state was:
   * after the end, while playing and while paused. Unlike `seekTo` it does not keep a pause.
   * @throws {Error} `PCM_PLAYER_NOT_FOUND` — player id is unknown.
   * @throws {Error} `PCM_PLAYER_DESTROYED` — player was already destroyed.
   * @throws {Error} `PCM_PLAYER_FAILED` — native restart failed.
   * @throws {Error} `AUDIO_BUFFER_SOURCE_MODIFIED` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `PCM_PLAYER_OUT_OF_MEMORY` — after the player failed (it stays registered and rejects with its error until destroy()).
   */
  restart(): Promise<void>;

  /**
   * Read the player's state and playback position (pull). Prefer `onPosition` for UI.
   * @throws {Error} `PCM_PLAYER_NOT_FOUND` — player id is unknown.
   * @throws {Error} `PCM_PLAYER_DESTROYED` — player was already destroyed.
   * @throws {Error} `PCM_PLAYER_FAILED` — native status read failed.
   * @throws {Error} `AUDIO_BUFFER_SOURCE_MODIFIED` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — after the player failed (it stays registered and rejects with its error until destroy()).
   * @throws {Error} `PCM_PLAYER_OUT_OF_MEMORY` — after the player failed (it stays registered and rejects with its error until destroy()).
   */
  getStatus(): Promise<PcmPlayerStatus>;

  /**
   * Stop playback and release native resources.
   * After this call the player is invalid — do not call other methods.
   * Idempotent in JS; typically does not throw.
   */
  destroy(): Promise<void>;
}

/** Error codes of the PCM player. */
export const PcmPlayerErrorCode = {
  BUFFER_NOT_FOUND: 'PCM_PLAYER_BUFFER_NOT_FOUND',
  DESTROYED: 'PCM_PLAYER_DESTROYED',
  FAILED: 'PCM_PLAYER_FAILED',
  INVALID_CONFIG: 'PCM_PLAYER_INVALID_CONFIG',
  NOT_FOUND: 'PCM_PLAYER_NOT_FOUND',
  OUT_OF_MEMORY: 'PCM_PLAYER_OUT_OF_MEMORY',
  SEEK_OUT_OF_RANGE: 'PCM_PLAYER_SEEK_OUT_OF_RANGE',
  BUFFER_KIND_MISMATCH: 'PCM_PLAYER_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_RECORDING: 'PCM_PLAYER_BUFFER_NOT_RECORDING',
  SAMPLE_RATE_MISMATCH: 'PCM_PLAYER_SAMPLE_RATE_MISMATCH',
  CHANNEL_COUNT_MISMATCH: 'PCM_PLAYER_CHANNEL_COUNT_MISMATCH',
} as const;
