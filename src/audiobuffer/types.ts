/**
 * Pipeline audio buffer types for react-native-sherpa-onnx/audiobuffer.
 *
 * Two core buffer kinds:
 * - OfflinePcmBuffer: immutable, fully populated PCM data (from file, samples, or live snapshot)
 * - LivePcmBuffer: streaming, mutable PCM with recording/finished state machine
 */

import type { StreamEventSpec } from '../pipeline/streamEvents';
import type { SegmentationPolicy } from '../segment/engine-types';
export type { AudioTimeRange } from '../audio/types';

// ========== Buffer Kinds ==========

export type PipelineBufferKind = 'offlinePcmBuffer' | 'livePcmBuffer';

// ========== Buffer States ==========

/** State of an offline buffer (always immutable). */
export type OfflineBufferState = 'immutable';

/** State of a live buffer. recording → finished (no reverse). */
export type LiveBufferState = 'recording' | 'finished';

// ========== Info Types ==========

/** Info returned by all pipeline audio buffer operations (offline). */
export interface OfflineAudioBufferInfo {
  bufferId: string;
  kind: 'offlinePcmBuffer';
  state: 'immutable';
  sampleRate: number;
  /** 1 for mono. Greater than 1 only for `forceMono: false` decodes (interleaved samples). */
  channelCount: number;
  /** Total interleaved samples across all channels (frames * `channelCount`). */
  numSamples: number;
  /** `numSamples / channelCount / sampleRate`, in microseconds (computed natively from the frames). */
  durationUs: number;
  /** Storage strategy: "ram" for heap-backed, "mmap" for memory-mapped file. */
  storageKind?: 'ram' | 'mmap';
}

/**
 * Strongly-typed reference returned by offline buffer creation functions.
 * Includes both metadata and branded handle.
 */
export interface OfflineAudioBufferRef {
  info: OfflineAudioBufferInfo;
  bufferId: OfflineBufferHandle;
}

/**
 * Strongly-typed reference returned by `createEmptyLiveAudioBuffer` (recording state).
 * Includes metadata, branded recording handle, and event unsubscribe.
 *
 * `info` is a snapshot from buffer creation (or from your last call to
 * `refreshLiveAudioBufferInfo` / `refreshLiveAudioBufferRef`). It is not updated
 * when samples are appended. After finalize, use the return value of
 * `finalizeLiveAudioBuffer` (`LiveAudioBufferFinishedRef.info`), not this snapshot.
 *
 * For live duration while recording, prefer `onFramesAppended` → `totalSamplesWritten`.
 */
export interface LiveAudioBufferRef {
  info: LiveAudioBufferInfo;
  bufferId: LiveBufferHandleRecording;
  unsubscribeEvents: () => void;
}

/**
 * Authoritative metadata after `finalizeLiveAudioBuffer` (`state === 'finished'`).
 */
export type LiveAudioBufferFinishedRef = {
  bufferId: LiveBufferHandleFinished;
  info: LiveAudioBufferInfo;
};

/** Argument that resolves to an offline audio buffer native id. */
export type OfflineAudioBufferIdSource =
  | OfflineAudioBufferRef
  | OfflineBufferHandle
  | string;

/** Argument that resolves to a live audio buffer native id (recording or finished). */
export type LiveAudioBufferIdSource =
  | LiveAudioBufferRef
  | LiveAudioBufferFinishedRef
  | LiveBufferHandleRecording
  | LiveBufferHandleFinished
  | string;

/** Argument for APIs that accept any pipeline audio buffer (ref, last-fetched info, handle, or raw id). */
export type PipelineAudioBufferIdSource =
  | OfflineAudioBufferRef
  | LiveAudioBufferRef
  | LiveAudioBufferFinishedRef
  | PipelineAudioBufferInfo
  | OfflineBufferHandle
  | LiveBufferHandle
  | string;

/** Live audio buffer in `recording` state (mic, append, finalize input). */
export type LiveAudioBufferRecordingSource =
  | LiveAudioBufferRef
  | LiveBufferHandleRecording
  | string;

/** Info returned by all pipeline audio buffer operations (live). */
export interface LiveAudioBufferInfo {
  bufferId: string;
  kind: 'livePcmBuffer';
  state: LiveBufferState;
  sampleRate: number;
  channelCount: number;
  numSamples: number;
  /** Retained frames in microseconds (computed natively from the frames). */
  durationUs: number;
  totalSamplesWritten: number;
  /** Ring cache evictions. Not data loss when spool is active. */
  ringEvictedSamples: number;
  hasActiveSpool: boolean;
  /**
   * `true` after a write to the spool file failed (full disk, quota, the file went away).
   * The recording goes on in the ring; the spool stops at its last good sample, so the file
   * no longer holds the whole session and a `fullIfSpooled` conversion or transfer rejects
   * with `AUDIO_TRANSFER_SPOOL_UNAVAILABLE` (the live buffer stays valid). Read it with
   * {@link refreshLiveAudioBufferInfo}; `finalizeLiveAudioBuffer` returns it fresh.
   */
  spoolFailed: boolean;
}

/** Discriminated union of all pipeline audio buffer info types. */
export type PipelineAudioBufferInfo =
  | OfflineAudioBufferInfo
  | LiveAudioBufferInfo;

// ========== Branded Handle Types ==========

/**
 * Branded handle for an offline audio buffer.
 * Compile-time guard: only offline buffer IDs are accepted where OfflineBufferHandle is required.
 */
export type OfflineBufferHandle = string & {
  readonly __brand: 'OfflineBufferHandle';
};

/**
 * Branded handle for a live audio buffer in recording state.
 * STT-Streaming, PCM Player (live), Enhancement-Streaming accept this.
 */
export type LiveBufferHandleRecording = string & {
  readonly __brand: 'LiveBufferHandleRecording';
};

/**
 * Branded handle for a live audio buffer in finished state.
 * STT (offline), Alignment, Enhancement (offline) accept this.
 */
export type LiveBufferHandleFinished = string & {
  readonly __brand: 'LiveBufferHandleFinished';
};

/** Any live buffer handle (recording or finished). */
export type LiveBufferHandle =
  | LiveBufferHandleRecording
  | LiveBufferHandleFinished;

/** Any pipeline audio buffer handle. */
export type PipelineBufferHandle = OfflineBufferHandle | LiveBufferHandle;

// ========== Live Append Events ==========

/** Ingress path that appended PCM into a live buffer (mic, JS append, file decode, …). */
export type LiveAudioIngressSource =
  | 'mic'
  | 'append'
  | 'append_offline'
  | 'file_ingest';

/** Native pipeline worker that appended PCM into a live output buffer. */
export type LiveAudioPipelineWriter = 'enhancement' | 'tts' | 'separation';

export type LiveAudioAppendKind = 'ingress' | 'pipeline' | 'mixed';

interface LiveAudioBufferFramesAppendedBase {
  liveBufferId: string;
  sampleRate: number;
  frameCount: number;
  totalSamplesWritten: number;
}

/** New frames were appended to a live buffer (discriminated by append kind). */
export type LiveAudioBufferFramesAppendedEvent =
  | (LiveAudioBufferFramesAppendedBase & {
      appendKind: 'ingress';
      ingressSource: LiveAudioIngressSource;
    })
  | (LiveAudioBufferFramesAppendedBase & {
      appendKind: 'pipeline';
      pipelineWriter: LiveAudioPipelineWriter;
    })
  | (LiveAudioBufferFramesAppendedBase & {
      appendKind: 'mixed';
    });

/**
 * Live-buffer error event: the mic capture ended after it had started. The audio recorded up to
 * then stays in the buffer; finalize it as usual. A mic that cannot start rejects
 * `startMicToLiveAudioBuffer` instead.
 */
export interface LiveAudioBufferErrorEvent {
  liveBufferId?: string;
  message: string;
  /**
   * `AUDIO_MIC_INPUT_LOST` (no input any more, or the recorder died / delivered no audio and one
   * rebuild did not help) or `AUDIO_MIC_SESSION_RESET_FAILED` (iOS: the audio session could not
   * be rebuilt after the media services were reset). Absent for other failures.
   */
  code?: string;
}

/** Microphone input a capture is routed to (ids and kinds match `listAvailableInputDevices`). */
export interface LiveAudioMicInput {
  id: string;
  name: string;
  /** `built_in_mic`, `bluetooth`, `wired_headset`, `usb`, `line`, ... */
  kind: string;
}

/** The mic input changed while recording; the capture went on in the same buffer. */
export interface LiveAudioMicInputChangedEvent {
  liveBufferId: string;
  /** The new input; `null` when the system reports none. */
  input: LiveAudioMicInput | null;
  reason: 'routeChange' | 'rebuild' | 'resume';
}

/** Why a mic capture is paused. */
export type MicPauseReason = 'user' | 'interruption' | 'input_lost';

/**
 * The capture paused (always with a reason, never silently). Nothing is appended and no live
 * results arrive until resume; the buffer, spool and live session stay the same.
 * `user`: `pauseMicToLiveAudioBuffer`. `interruption`: call, Siri, alarm, another app holds the
 * mic. `input_lost`: no input left or the recorder died (an error event with the code comes too).
 */
export interface LiveAudioMicPausedEvent {
  liveBufferId: string;
  reason: MicPauseReason;
}

/** The capture was resumed in the same buffer. */
export interface LiveAudioMicResumedEvent {
  liveBufferId: string;
}

/** State of the mic capture. */
export interface MicCaptureState {
  state: 'idle' | 'recording' | 'paused';
  /** Set while `paused`. */
  pauseReason: MicPauseReason | null;
  liveBufferId: string | null;
}

/**
 * The interruption is over. `shouldResume` is the system hint. The capture stays paused: call
 * `resumeMicToLiveAudioBuffer`, or stop and finalize.
 */
export interface LiveAudioMicInterruptionEndedEvent {
  liveBufferId: string;
  shouldResume: boolean;
}

/** Callback set for live buffer append/error events. */
export interface LiveAudioBufferCallbacks {
  onFramesAppended?: (event: LiveAudioBufferFramesAppendedEvent) => void;
  onSegment?: (event: LiveAudioBufferSegmentEvent) => void;
  onError?: (event: LiveAudioBufferErrorEvent) => void;
  onMicInputChanged?: (event: LiveAudioMicInputChangedEvent) => void;
  onMicPaused?: (event: LiveAudioMicPausedEvent) => void;
  onMicResumed?: (event: LiveAudioMicResumedEvent) => void;
  onMicInterruptionEnded?: (event: LiveAudioMicInterruptionEndedEvent) => void;
}

export type AudioSegmentationMode = 'off' | 'manual' | 'auto';

export interface AudioSegmentationConfig {
  mode?: AudioSegmentationMode;
  policy?: SegmentationPolicy;
}

/**
 * Notify-only speech-segment commit on a live audio buffer.
 * Timing/routing scalars only — no embedded `SpeechSegment` / payload.
 * Pull SegmentMeta via segmentbuffer `readLiveSegment` when needed.
 */
export interface LiveAudioBufferSegmentEvent {
  liveBufferId: string;
  segmentBufferId: string;
  segmentId: string;
  segmentIndex: number;
  totalSegments: number;
  startSample: number;
  endSample: number;
  sampleRate: number;
  /** Length of the segment, in µs. */
  durationUs: number;
  confidence?: number;
  reason?: string;
  source?: string;
  createdAtMs?: number;
}

// ========== Creation Options ==========

// ========== Retention Policy ==========

/**
 * Controls on-disk retention of appended samples.
 *
 * - 'auto' (default): a spool in a temporary file that keeps the whole session (as 'session').
 * - 'session': spool retains every sample until buffer release.
 * - 'none': no spool; ring-only; lossless only if consumer never lags.
 * - { mode: 'maxDuration', maxMs, path? }: the spool keeps at least the newest `maxMs`
 *   (a finite number > 0) and deletes older samples once a quarter of the cap more has piled
 *   up, so it holds between `maxMs` and 1.25 x `maxMs`. A cursor or reader behind the
 *   kept samples goes on from the oldest one kept; `fullIfSpooled` copies, transfers and saves
 *   of the finished buffer hold the kept tail. `totalSamplesWritten` still counts the session.
 * - { mode: 'path', path, trim? }: explicit persistence path; `trim: { maxMs }` caps it
 *   like `{ mode: 'maxDuration' }`, `'auto'` / `'session'` keep the whole session.
 *
 * A spool file the SDK creates itself is deleted on release; a `path` you pass is kept.
 *
 * A `path` you pass may be mapped, not copied, by the offline buffer a `fullIfSpooled`
 * conversion or transfer creates. While that buffer lives, do not truncate or overwrite the
 * file in place; deleting, moving or replacing it is fine, and recording or saving to the
 * same path through the SDK is safe. An in-place change from outside rejects the buffer's
 * next read, playback or save with `AUDIO_BUFFER_SOURCE_MODIFIED`. Only the SDK's own writes
 * are guarded: a `content://` destination and other writers are not protected. Keep it in the
 * app's own storage with default file protection.
 */
export type LiveBufferRetention =
  | 'auto'
  | 'session'
  | 'none'
  | { mode: 'maxDuration'; maxMs: number; path?: string }
  | {
      mode: 'path';
      path: string;
      trim?: 'auto' | 'session' | { maxMs: number };
    };

/** Backpressure mode for producer append operations. */
export type AppendBackpressure = 'none' | 'block';

/** Options for creating an empty live audio buffer. */
export interface CreateEmptyLiveAudioBufferOptions {
  /**
   * Sample rate in Hz (e.g. 16000, 44100).
   * Default: 16000 when omitted.
   */
  sampleRate?: number;
  /** Number of channels. Only 1 (mono) is supported. */
  channelCount?: number;
  /**
   * Duration of the in-memory ring cache in ms. Default: 60 000. The ring holds at least
   * one second. Samples older than this may still be readable via spool.
   */
  ringMs?: number;
  /**
   * Controls on-disk retention of appended samples.
   * Default: 'auto'.
   */
  retention?: LiveBufferRetention;

  /**
   * High-frequency data-plane events for this live buffer.
   * - `framesAppended`: new PCM was appended (mic, spool, STT, etc.)
   * When `streamEvents.framesAppended` is omitted, events are opt-in if `onFramesAppended` is set.
   */
  streamEvents?: {
    framesAppended?: StreamEventSpec;
  };

  /**
   * Segmentation mode for this live audio buffer.
   * Default: `off`.
   */
  segmentation?: AudioSegmentationConfig;

  /** Optional JS callback for producer-agnostic append events. */
  onFramesAppended?: (event: LiveAudioBufferFramesAppendedEvent) => void;
  /** Optional JS callback for segment commit events. */
  onSegment?: (event: LiveAudioBufferSegmentEvent) => void;
  /** Optional JS callback for live-buffer errors. */
  onError?: (event: LiveAudioBufferErrorEvent) => void;
  /** Optional JS callback: the mic input changed while recording. */
  onMicInputChanged?: (event: LiveAudioMicInputChangedEvent) => void;
  /** Optional JS callback: the mic capture was paused by an interruption. */
  onMicPaused?: (event: LiveAudioMicPausedEvent) => void;
  onMicResumed?: (event: LiveAudioMicResumedEvent) => void;
  /** Optional JS callback: the interruption ended (`shouldResume` is the system hint). */
  onMicInterruptionEnded?: (event: LiveAudioMicInterruptionEndedEvent) => void;
}

/** Mode for creating an offline buffer from a live buffer. */
export type OfflineFromLiveMode = 'fullIfSpooled' | 'windowSnapshot';

/**
 * Options for {@link createOfflineAudioBufferFromLive}.
 *
 * `targetSampleRateHz` semantics (buffer→buffer; keep-source default):
 * - omitted / undefined: keep the live buffer's sample rate (no resample)
 * - 0: keep the live buffer's sample rate
 * - > 0: force that rate (native band-limited resample when different)
 */
export type OfflineFromLiveOptions = {
  mode?: OfflineFromLiveMode;
  targetSampleRateHz?: number;
};

/**
 * Options for {@link createOfflineAudioBufferFromOffline}.
 *
 * `targetSampleRateHz` semantics match {@link OfflineFromLiveOptions}
 * (omit/`0` keep source; `> 0` force).
 */
export type OfflineFromOfflineOptions = {
  targetSampleRateHz?: number;
  /**
   * Copy only `[fromUs, toUs)` of the source, in µs (clamped to its length;
   * either end alone is allowed: default the start / the end). The source is
   * read in place; a range lying outside it rejects with
   * `AUDIO_INVALID_ARGUMENT`. A multi-channel source keeps its channels; a
   * new rate needs a mono source.
   */
  fromUs?: number;
  toUs?: number;
};

/** Options for {@link createOfflineAudioBufferFromDifference}. */
export type OfflineFromDifferenceOptions = {
  /**
   * Factor applied to `part` before it is subtracted: the result is
   * `mix - gain * part`. Finite number, default `1`.
   */
  gain?: number;
};

/** Options for {@link createOfflineAudioBufferFromRanges}. */
export interface OfflineFromRangesOptions {
  /** Silence inserted between two copied ranges, in µs (default `0`). */
  gapUs?: number;
  /**
   * Output sample rate. omitted / `0`: keep the source rate; `> 0`: resample
   * the result to that rate (one more native pass, see the docs).
   */
  targetSampleRateHz?: number;
  /** Stops the copy between two chunks; the call rejects with `ORCHESTRATION_CANCELLED`. */
  signal?: AbortSignal;
  /** Called after each copied chunk with the done fraction (`0`–`1`). */
  onProgress?: (fraction: number) => void;
}

/** Where one copied range sits in the source and in the result, in µs (from the frames). */
export interface AudioRangeMapping {
  sourceStartUs: number;
  sourceEndUs: number;
  outputStartUs: number;
  outputEndUs: number;
}

/**
 * Result of {@link createOfflineAudioBufferFromRanges}: the new offline buffer
 * plus one `mapping` entry per copied range, in output order.
 */
export interface OfflineAudioBufferFromRangesRef extends OfflineAudioBufferRef {
  mapping: AudioRangeMapping[];
}

/** Mode for transferring a live spool into a new offline buffer (ownership handover). */
export type OfflineTransferFromLiveMode = 'fullIfSpooled';

// ========== Error Codes ==========

export const PipelineAudioErrorCode = {
  BUFFER_NOT_FOUND: 'AUDIO_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'AUDIO_BUFFER_KIND_MISMATCH',
  INVALID_ARGUMENT: 'AUDIO_INVALID_ARGUMENT',
  INVALID_STATE: 'AUDIO_INVALID_STATE',
  SAMPLE_RATE_MISMATCH: 'AUDIO_SAMPLE_RATE_MISMATCH',
  CHANNEL_COUNT_MISMATCH: 'AUDIO_CHANNEL_COUNT_MISMATCH',
  FILE_NOT_FOUND: 'AUDIO_FILE_NOT_FOUND',
  FILE_READ_FAILED: 'AUDIO_FILE_READ_FAILED',
  FILE_WRITE_FAILED: 'AUDIO_FILE_WRITE_FAILED',
  SPOOL_UNAVAILABLE: 'AUDIO_SPOOL_UNAVAILABLE',
  CAPTURE_FAILED: 'AUDIO_CAPTURE_FAILED',
  MIC_INPUT_LOST: 'AUDIO_MIC_INPUT_LOST',
  MIC_SESSION_RESET_FAILED: 'AUDIO_MIC_SESSION_RESET_FAILED',
  BUFFER_NOT_RECORDING: 'AUDIO_BUFFER_NOT_RECORDING',
  CURSOR_LAG_EXCEEDED: 'AUDIO_CURSOR_LAG_EXCEEDED',
  TRANSFER_INVALID_STATE: 'AUDIO_TRANSFER_INVALID_STATE',
  TRANSFER_SPOOL_UNAVAILABLE: 'AUDIO_TRANSFER_SPOOL_UNAVAILABLE',
  TRANSFER_CURSORS_ACTIVE: 'AUDIO_TRANSFER_CURSORS_ACTIVE',
  BUFFER_INVALIDATED: 'AUDIO_BUFFER_INVALIDATED',
  BUFFER_SOURCE_MODIFIED: 'AUDIO_BUFFER_SOURCE_MODIFIED',
  INTERNAL_ERROR: 'AUDIO_INTERNAL_ERROR',
  APPEND_CANCELLED: 'AUDIO_APPEND_CANCELLED',
  JSI_NOT_INSTALLED: 'AUDIO_JSI_NOT_INSTALLED',
  SPOOL_CREATE_FAILED: 'AUDIO_SPOOL_CREATE_FAILED',
} as const;

export type PipelineAudioErrorCodeValue =
  (typeof PipelineAudioErrorCode)[keyof typeof PipelineAudioErrorCode];

// ========== Audio Decode Types ==========

/** Options for decoding an audio file into a pipeline buffer. */
export interface AudioDecodeOptions {
  /**
   * Target sample rate in Hz for decode output.
   * - omitted / undefined: defaults to 16000 Hz
   * - 0: keep source file's native sample rate
   * - > 0: resample to exactly this rate
   *
   * FFmpeg SwrContext resamples during decode (no second pass).
   */
  targetSampleRateHz?: number;

  /**
   * Force mono downmix. Default: true.
   * When true and source is stereo/multi-channel, downmixed during decode.
   * When false, the multi-channel layout is kept: the resulting buffer reports the source
   * `channelCount` and holds interleaved samples (L, R, L, R, ...).
   */
  forceMono?: boolean;

  /**
   * Cancel the decode operation. When aborted, already-decoded data is retained
   * (offline: promise rejects; live: buffer stays recording with partial data).
   */
  signal?: AbortSignal;

  /**
   * Progress callback. Fired periodically during decode.
   * `percent` is always provided (estimated from file size when container
   * does not declare duration).
   */
  onProgress?: (event: DecodeProgressEvent) => void;

  /**
   * When `false`, FFmpeg will not fall back to `avformat_open_input` auto-probe
   * after the extension-specific demuxer fails. Default: `true`.
   */
  allowDemuxerAutoProbe?: boolean;
}

/** Options for `createOfflineAudioBufferFromSamples`. */
export interface OfflineFromSamplesOptions {
  /**
   * Target sample rate in Hz for the created offline buffer.
   * - omitted / undefined: defaults to 16000 Hz
   * - 0: keep the provided input sample rate
   * - > 0: resample to exactly this rate before creating the buffer
   */
  targetSampleRateHz?: number;
}

/** Progress event emitted during audio file decode. */
export interface DecodeProgressEvent {
  /** Number of output frames decoded so far. */
  framesDecoded: number;
  /**
   * Estimated total output frames. Exact when container provides duration,
   * estimated from file size and bitrate otherwise.
   */
  totalFramesEstimate: number;
  /** Progress 0–100. Always provided (estimated when exact value unavailable). */
  percent: number;
  /** Source file's original sample rate (before resampling). */
  sourceSampleRate: number;
  /** Source file's original channel count (before downmix). */
  sourceChannels: number;
}

// ========== File Ingest Types (Live Buffer) ==========

/**
 * Handle for a running file ingest operation on a live buffer.
 * Returned by `ingestFileToLiveAudioBuffer`.
 */
export interface FileIngestHandle {
  /** Unique ingest operation id (native-generated). */
  readonly ingestId: string;

  /** The live buffer being ingested into. */
  readonly liveBufferId: string;

  /**
   * Promise that resolves when ingest completes (all chunks decoded and appended).
   * Rejects on decode error or cancellation.
   * @throws {Error} `DECODE_CANCELLED` — ingest was cancelled.
   * @throws {Error} `DECODE_INTERNAL_ERROR` — native ingest failed.
   */
  readonly done: Promise<FileIngestResult>;

  /**
   * Cancel the ingest. Already-appended samples are retained.
   * Buffer stays in `recording` state. Equivalent to aborting the signal.
   */
  cancel(): void;

  /** Query ingest status. Non-blocking. */
  getStatus(): Promise<FileIngestStatus>;
}

/** Result returned when file ingest completes successfully. */
export interface FileIngestResult {
  /** Total frames appended to the live buffer from this ingest. */
  totalFramesIngested: number;
  /** Source file's original sample rate. */
  sourceSampleRate: number;
  /** Source file's original channel count. */
  sourceChannels: number;
  /** Whether the buffer was auto-finalized after ingest. */
  autoFinalized: boolean;
}

/** Status snapshot of a running file ingest operation. */
export interface FileIngestStatus {
  /** Whether the ingest is still running. */
  isRunning: boolean;
  /** Frames decoded and appended so far. */
  framesIngested: number;
  /** Estimated total frames (same semantics as DecodeProgressEvent). */
  totalFramesEstimate: number;
  /** Progress 0–100. */
  percent: number;
  /** Error message if ingest failed (undefined while running or on success). */
  error?: string;
}

/** Options for `ingestFileToLiveAudioBuffer`. */
export interface FileIngestOptions extends AudioDecodeOptions {
  /**
   * The file is always decoded (and resampled) to the live buffer's own sample rate, so the
   * appended samples play at the right speed. Omit it (or pass `0`) for that. Any other value
   * than the buffer's rate rejects with `AUDIO_INVALID_ARGUMENT`; a negative or non-finite
   * value too.
   */
  targetSampleRateHz?: number;

  /**
   * Live buffers are mono-only, so file ingest always downmixes to mono.
   * Default: `true`. `false` is rejected with `AUDIO_INVALID_ARGUMENT`.
   */
  forceMono?: true;

  /**
   * Automatically finalize the live buffer when file ingest completes.
   * Default: `false`.
   *
   * When false, the buffer stays in `recording` state after ingest,
   * allowing further appends (more files, mic, samples).
   * When true, the buffer transitions to `finished` after the last chunk.
   */
  autoFinalize?: boolean;

  /**
   * Producer backpressure mode.
   * - 'block' (default for file ingest): the decoder stays at most the ring (`ringMs`) ahead
   *   of the slowest reader of the buffer (a PCM player, a pipeline), so it runs at the
   *   reader's pace and waits while a reader is paused. With no reader it does not wait.
   *   `cancel()`, the reader ending or the buffer being released ends the wait.
   * - 'none': decoder runs at full speed; readers behind the ring read from the spool.
   */
  backpressure?: AppendBackpressure;
}

// ========== Decode Error Codes ==========

/** Error codes for audio decode operations (DECODE_* family). */
export const DecodeErrorCode = {
  /** File not found or fd invalid. */
  NOT_FOUND: 'DECODE_NOT_FOUND',
  /** FFmpeg could not open/probe the input (unsupported or corrupted container). */
  OPEN_FAILED: 'DECODE_OPEN_FAILED',
  /** No audio stream found in container. */
  NO_AUDIO_STREAM: 'DECODE_NO_AUDIO_STREAM',
  /** Decoder initialization failed (unsupported codec). */
  CODEC_UNSUPPORTED: 'DECODE_CODEC_UNSUPPORTED',
  /** Error during decode loop (corrupted frames, read error). */
  FAILED: 'DECODE_FAILED',
  /** Resampling/downmix configuration failed. */
  RESAMPLE_FAILED: 'DECODE_RESAMPLE_FAILED',
  /** Operation cancelled via AbortSignal. */
  CANCELLED: 'DECODE_CANCELLED',
  /** Permission denied accessing the source. */
  /** Generic internal decode error. */
  INTERNAL_ERROR: 'DECODE_INTERNAL_ERROR',
  EMPTY: 'DECODE_EMPTY',
  INVALID_SOURCE: 'DECODE_INVALID_SOURCE',
  FORMAT_UNSUPPORTED: 'DECODE_FORMAT_UNSUPPORTED',
  UNSUPPORTED: 'DECODE_UNSUPPORTED',
} as const;

export type DecodeErrorCodeValue =
  (typeof DecodeErrorCode)[keyof typeof DecodeErrorCode];
