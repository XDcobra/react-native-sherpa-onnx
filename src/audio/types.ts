import type { FileSource } from '../fileio/types';
import type { PipelineAudioBufferIdSource } from '../audiobuffer/types';

/**
 * Supported output formats for audio save operations.
 * WAV is always 16-bit signed PCM.
 */
export type AudioOutputFormat =
  | 'wav'
  | 'mp3'
  | 'flac'
  | 'aac'
  | 'm4a'
  | 'opus'
  | 'webm'
  | 'mkv'
  | 'ogg';

/**
 * Input for audio save operations.
 *
 * - PipelineAudioBufferIdSource: save an existing offline or finalized live buffer.
 * - FileSource: direct file-to-file encode (no buffer registry involvement).
 */
export type AudioSaveInput = PipelineAudioBufferIdSource | FileSource;

/**
 * Progress event emitted during audio save operations (native `audioSaveProgress`).
 *
 * Sequence for one save: `encode` events while samples are written to the encoder, sent
 * when the percent moved by at least 1 or 100 ms passed, then exactly one `finalize` event
 * with `percent: 100` before the promise resolves. Percent never goes back. A failed or
 * cancelled save sends no `finalize` event.
 */
export interface AudioSaveProgressEvent {
  /** Unique operation identifier for correlation. */
  operationId: string;
  /**
   * `encode`: frames are being written. `finalize`: the file is complete (always 100 %).
   * `decode` is reserved for a separate decode stage and is not sent at present;
   * `FileSource` input reports `encode` progress like buffer input.
   */
  phase: 'decode' | 'encode' | 'finalize';
  /** Frames (per channel, at the input sample rate) written to the encoder so far. */
  framesProcessed: number;
  /**
   * Frames that will be written: the whole input or the sum of the selected `ranges`
   * (0 if unknown). When `ranges` are cut from a decoded file (a `FileSource` or a live
   * buffer with a spool file) it comes from the range bounds and can be larger than the
   * audio the file holds. In the `finalize` event it equals `framesProcessed`.
   */
  totalFramesEstimate: number;
  /** `framesProcessed / totalFramesEstimate` as 0–99 while encoding (0 when unknown); 100 in `finalize`. */
  percent: number;
}

/**
 * Half-open time range `[fromUs, toUs)` in microseconds of the audio.
 * Used by {@link SaveAudioOptions.ranges} and `createOfflineAudioBufferFromRanges`.
 */
export type AudioTimeRange = {
  fromUs: number;
  /** Exclusive end; must be greater than `fromUs`. */
  toUs: number;
};

/**
 * Options for audio save operations.
 */
export interface SaveAudioOptions {
  /**
   * Target sample rate. Semantics depend on format:
   * - WAV:  0 or omitted = source's native sample rate. Explicit value = resample.
   * - MP3:  0 = 44100 (default). Allowed: 32000, 44100, 48000.
   * - Opus/WEBM/MKV/OGG: 0 = 48000 (default). Allowed: 8000, 12000, 16000, 24000, 48000.
   * - FLAC/AAC/M4A: 0 = source's native rate. Explicit value = resample.
   */
  outputSampleRateHz?: number;

  /**
   * Encoding quality hint for lossy formats.
   * Mapped to format-specific internal settings:
   * - MP3:  low=64kbps, medium=128kbps, high=192kbps
   * - AAC:  low=64kbps, medium=128kbps, high=192kbps
   * - Opus: low=24kbps, medium=64kbps, high=128kbps
   * Ignored for lossless formats (WAV, FLAC).
   * Overridden by explicit `bitrate` if both are set.
   */
  quality?: 'low' | 'medium' | 'high';

  /**
   * Target bitrate in kbps for lossy formats.
   * Takes precedence over `quality` if both are specified.
   * Ignored for lossless formats (WAV, FLAC).
   * 0 or omitted = use `quality` mapping or codec default.
   */
  bitrate?: number;

  /**
   * Optional time ranges to export (concatenated in order).
   * Omitted / empty = full input (current behavior).
   * Overlapping/touching ranges are normalized (merged) before encode.
   * Units are microseconds; `toUs` is exclusive.
   */
  ranges?: ReadonlyArray<AudioTimeRange>;

  /** AbortSignal to cancel the save operation. */
  signal?: AbortSignal;

  /**
   * Progress callback, fed by native `audioSaveProgress` events of this save
   * (see {@link AudioSaveProgressEvent} for the event sequence and throttling).
   */
  onProgress?: (event: AudioSaveProgressEvent) => void;
}

/**
 * Error codes for audio save operations.
 * String values use the `AUDIO_SAVE_*` prefix.
 */
export const AudioSaveErrorCode = {
  /** Buffer not found in native registry. */
  BUFFER_NOT_FOUND: 'AUDIO_SAVE_BUFFER_NOT_FOUND',
  /** Live buffer is still in recording state — must be finalized first. */
  BUFFER_NOT_FINALIZED: 'AUDIO_SAVE_BUFFER_NOT_FINALIZED',
  /** Live buffer reference became invalid after ownership transfer/disposal. */
  BUFFER_INVALIDATED: 'AUDIO_SAVE_BUFFER_INVALIDATED',
  /** Buffer contains zero samples. */
  BUFFER_EMPTY: 'AUDIO_SAVE_BUFFER_EMPTY',
  /** Source file not found or not readable (FileSource input). */
  SOURCE_NOT_FOUND: 'AUDIO_SAVE_SOURCE_NOT_FOUND',
  /** Unsupported format or format unavailable. */
  UNSUPPORTED_FORMAT: 'AUDIO_SAVE_UNSUPPORTED_FORMAT',
  /** Invalid outputSampleRateHz for the requested format. */
  INVALID_SAMPLE_RATE: 'AUDIO_SAVE_INVALID_SAMPLE_RATE',
  /** Native encoding/conversion error. */
  ENCODE_FAILED: 'AUDIO_SAVE_ENCODE_FAILED',
  /** Output file could not be written. */
  FILE_WRITE_FAILED: 'AUDIO_SAVE_FILE_WRITE_FAILED',
  /** Destination resolved to an invalid/empty output path. */
  DESTINATION_INVALID: 'AUDIO_SAVE_DESTINATION_INVALID',
  /** A range has NaN/inverted bounds (`toUs` must be > `fromUs`). */
  INVALID_RANGE: 'AUDIO_SAVE_INVALID_RANGE',
  /** Operation was cancelled via AbortSignal. */
  CANCELLED: 'AUDIO_SAVE_CANCELLED',
} as const;

export type AudioSaveErrorCode =
  (typeof AudioSaveErrorCode)[keyof typeof AudioSaveErrorCode];

// ── Pipeline Audio Session Types ──────────────────────────────────────────

/**
 * Audio profile describing the current session profile.
 * - 'inactive': No audio owners registered.
 * - 'playback': At least one PCM player active, no mic.
 * - 'duplex': Mic capture active (implies PlayAndRecord on iOS).
 */
export type PipelineAudioProfile = 'inactive' | 'playback' | 'duplex';

/**
 * Configuration for the pipeline audio session coordinator.
 */
export interface PipelineAudioSessionConfig {
  /**
   * If true, the audio session remains active even when no owners are registered.
   * On iOS this prevents AVAudioSession deactivation; on Android it holds AudioFocus.
   * Default: false.
   */
  keepActiveWhenIdle?: boolean;
}

/**
 * Route preference for the pipeline audio session.
 * Device IDs are platform-specific:
 * - iOS: AVAudioSessionPortDescription.UID or special ids like 'ios_builtin_speaker', 'ios_builtin_receiver'.
 * - Android: AudioDeviceInfo.id (numeric string).
 */
export interface PipelineAudioRoutePreference {
  /** Preferred input device ID (mic). Null/undefined = system default. */
  inputDeviceId?: string | null;
  /** Preferred output device ID (speaker). Null/undefined = system default. */
  outputDeviceId?: string | null;
}

/** Unified audio device metadata for input/output route listing. */
export interface PipelineAudioDeviceInfo {
  /** Stable id for selection calls (platform-native device id/uid). */
  id: string;
  /** Human readable device name. */
  name: string;
  /** Normalized kind (built_in_mic, built_in_speaker, bluetooth, usb, ...). */
  kind: string;
  /** True when this device is currently active for the corresponding route. */
  selected: boolean;
  /** True when this is the platform/default fallback route. */
  default: boolean;
  /** Whether explicit selection is supported for this device on this platform. */
  canSelect: boolean;
}

/**
 * Snapshot of the current pipeline audio session state.
 */
export interface PipelineAudioSessionState {
  /** Whether the audio session is currently active. */
  active: boolean;
  /** Current computed profile. */
  profile: PipelineAudioProfile;
  /** Number of active mic owners. */
  activeMicOwners: number;
  /** Number of active PCM player owners. */
  activePcmOwners: number;
  /** Currently configured preferred input device ID, or null. */
  preferredInputDeviceId: string | null;
  /** Currently configured preferred output device ID, or null. */
  preferredOutputDeviceId: string | null;
  /** Currently routed input device ID, or null. */
  currentInputDeviceId: string | null;
  /** Currently routed output device ID, or null. */
  currentOutputDeviceId: string | null;
}

/** Error codes of the audio session API. */
export const AudioSessionErrorCode = {
  CONFIG_FAILED: 'AUDIO_SESSION_CONFIG_FAILED',
  ROUTE_FAILED: 'AUDIO_SESSION_ROUTE_FAILED',
  STATE_FAILED: 'AUDIO_SESSION_STATE_FAILED',
} as const;

export type AudioSessionErrorCode =
  (typeof AudioSessionErrorCode)[keyof typeof AudioSessionErrorCode];

/** Error codes of the native audio encoder. */
export const EncodeErrorCode = {
  ALREADY_FINISHED: 'ENCODE_ALREADY_FINISHED',
  CANCELLED: 'ENCODE_CANCELLED',
  CODEC_INIT_FAILED: 'ENCODE_CODEC_INIT_FAILED',
  CODEC_NOT_FOUND: 'ENCODE_CODEC_NOT_FOUND',
  FFMPEG_UNAVAILABLE: 'ENCODE_FFMPEG_UNAVAILABLE',
  FILE_OPEN_FAILED: 'ENCODE_FILE_OPEN_FAILED',
  FILE_WRITE_FAILED: 'ENCODE_FILE_WRITE_FAILED',
  FORMAT_INIT_FAILED: 'ENCODE_FORMAT_INIT_FAILED',
  FORMAT_UNSUPPORTED: 'ENCODE_FORMAT_UNSUPPORTED',
  INVALID_CHANNEL_COUNT: 'ENCODE_INVALID_CHANNEL_COUNT',
  INVALID_SAMPLE_RATE: 'ENCODE_INVALID_SAMPLE_RATE',
  INVALID_SESSION: 'ENCODE_INVALID_SESSION',
  NO_OUTPUT_PATH: 'ENCODE_NO_OUTPUT_PATH',
  RESAMPLE_INIT_FAILED: 'ENCODE_RESAMPLE_INIT_FAILED',
  RESAMPLE_UNAVAILABLE: 'ENCODE_RESAMPLE_UNAVAILABLE',
} as const;

export type EncodeErrorCode =
  (typeof EncodeErrorCode)[keyof typeof EncodeErrorCode];

/** Error codes of the audio probe. */
export const ProbeErrorCode = {
  DURATION_UNKNOWN: 'PROBE_DURATION_UNKNOWN',
  INTERNAL_ERROR: 'PROBE_INTERNAL_ERROR',
  INVALID_SOURCE: 'PROBE_INVALID_SOURCE',
  NOT_FOUND: 'PROBE_NOT_FOUND',
  NO_AUDIO_STREAM: 'PROBE_NO_AUDIO_STREAM',
  STREAM_INFO_FAILED: 'PROBE_STREAM_INFO_FAILED',
  UNSUPPORTED: 'PROBE_UNSUPPORTED',
  FORMAT_UNSUPPORTED: 'PROBE_FORMAT_UNSUPPORTED',
  OPEN_FAILED: 'PROBE_OPEN_FAILED',
} as const;

export type ProbeErrorCode =
  (typeof ProbeErrorCode)[keyof typeof ProbeErrorCode];
