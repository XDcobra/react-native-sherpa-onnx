/**
 * Pipeline text buffer types for react-native-sherpa-onnx/textbuffer.
 *
 * Two core buffer kinds:
 * - OfflineTextBuffer: immutable, fully populated text (STT result, imported text)
 * - LiveTextBuffer: streaming, mutable text with recording/finished state machine
 *
 * Text buffers are pipeline building blocks: STT writes results into them,
 * future TTS will consume them as input.
 */

import type { StreamEventSpec } from '../pipeline/streamEvents';
import type { SegmentationPolicy } from '../segment/engine-types';
import type { JsonValue } from './jsonMeta';

// ========== Buffer Kinds ==========

/** Pipeline text buffer discriminator (Info.kind). */
export type PipelineTextBufferKind = 'offlineTextBuffer' | 'liveTextBuffer';

// ========== Buffer States ==========

/** Offline text is immutable after population. */
export type OfflineTextBufferState = 'immutable';

/** Live text: recording → finished (no reverse). */
export type LiveTextBufferState = 'recording' | 'finished';

// ========== Spooling ==========

/** Spooling mode for live text buffers. */
export type TextBufferSpoolingMode = 'off' | 'auto' | 'on';

/** Spooling configuration passed to `createEmptyLiveTextBuffer`. */
export interface TextBufferSpoolingOptions {
  /**
   * Spooling mode.
   * - `off`: no spool file (only in-memory window/segment log)
   * - `auto`: activate spool once threshold is exceeded
   * - `on`: spool from the beginning
   *
   * Default: `on`
   */
  mode?: TextBufferSpoolingMode;
  /**
   * Optional explicit spool path.
   * When omitted, native chooses a temporary cache path.
   */
  path?: string;
  /**
   * Delete spool file on release.
   * Default: true when `path` is omitted; false when `path` is set.
   */
  temporary?: boolean;
  /**
   * Activation threshold for `mode: "auto"` in bytes.
   * Default: native/SDK.
   */
  thresholdBytes?: number;
}

/** Runtime spool status exposed in live buffer info snapshots. */
export interface LiveTextBufferSpoolInfo {
  mode: TextBufferSpoolingMode;
  enabled: boolean;
  ready: boolean;
  bytes: number;
  /** Optional native path (debug/advanced use). */
  path?: string;
}

// ========== Spatial Spans (OCR / text-layer provenance) ==========

/** Granularity of a spatial span over the hypothesis text. */
export type TextSpatialSpanLevel = 'line' | 'word' | 'block';

/**
 * Provenance of a spatial span.
 * - `ocr`: produced by an OCR engine from image pixels
 * - `textLayer`: native PDF text layer (no OCR)
 * - `markup`: EPUB / HTML markup extraction
 */
export type TextSpatialSpanOrigin = 'ocr' | 'textLayer' | 'markup';

/**
 * Optional spatial metadata linking a UTF-16 range of offline text to
 * pixel coordinates on a source image frame (OCR, PDF text layer, EPUB).
 */
export interface TextSpatialSpan {
  utf16Start: number;
  utf16End: number;
  level: TextSpatialSpanLevel;
  /**
   * Source offline ImageBuffer id for `ocr` spans.
   * Empty / omitted for `textLayer` (PDF) and `markup` when no image frame exists.
   */
  sourceImageBufferId?: string;
  frameIndex: number;
  /**
   * Quad corners x0,y0,…x3,y3.
   * OCR: decoded-frame pixels. textLayer: PDF user-space, top-left origin, y-down.
   */
  quad: [number, number, number, number, number, number, number, number];
  confidence?: number;
  origin: TextSpatialSpanOrigin;
  /** 1-based PDF page when origin is textLayer. */
  pageNumber?: number;
  /** OCR of a video frame: the frame's presentation time on the video, in µs. */
  ptsUs?: number;
  /** PDF user-space page size when origin is textLayer. */
  pageWidth?: number;
  pageHeight?: number;
  /** 0-based reading-order section (EPUB spine / FB2 / comic). */
  sectionIndex?: number;
  /** EPUB path / FB2 id / archive path when known. */
  href?: string;
}

// ========== Info Types ==========

/** Metadata for an offline text buffer (after STT population or import). */
export interface OfflineTextBufferInfo {
  bufferId: string;
  kind: 'offlineTextBuffer';
  state: OfflineTextBufferState;
  /** UTF-16 length of the full hypothesis string. */
  utf16Length: number;
  tokenCount: number;
  timestampCount: number;
  durationCount: number;
  /** Number of spatial spans (OCR / text-layer). Zero when absent. */
  spatialSpanCount: number;
  hasLang: boolean;
  hasEmotion: boolean;
  hasEvent: boolean;
  /** True when `spatialSpanCount > 0`. */
  hasSpatialSpans: boolean;
}

/** Metadata for a live text buffer (streaming STT, incremental). */
export interface LiveTextBufferInfo {
  bufferId: string;
  kind: 'liveTextBuffer';
  state: LiveTextBufferState;
  /** Monotonic: accepted UTF-16 units (including rewrites if model replaces entirely). */
  totalCharsWritten: number;
  /** Generation/revision for partial events (native coalescing). */
  revision: number;
  /** Number of committed segments currently retained in the segment log. */
  segmentCount: number;
  spool: LiveTextBufferSpoolInfo;
}

/** A committed text segment from a live text buffer segment log. */
export interface LiveTextSegment {
  text: string;
  source: LiveTextBufferPartialSource;
  segmentIndex: number;
  tokens?: string[];
  /** Start time of each token, in µs, relative to `startTimeUs`. */
  timestampsUs?: number[];
  /**
   * Start of this segment on the stream timeline, in µs since the first
   * sample fed to the recognizer. Read together with `timestampsUs` (set by
   * `includeTimestamps`). Absent for manually appended segments and for
   * models that report no token times (e.g. streaming paraformer).
   * Token `i` sits at `startTimeUs + timestampsUs[i]`.
   */
  startTimeUs?: number;
  /**
   * Opaque metadata dictionary attached to this segment.
   * Pipeline workers interpret feature-specific keys and fall back to pipeline defaults.
   *
   * Contract: Fabric-safe JSON tree (`JsonValue`) after bridge projection.
   * Soft limits: depth ≤ 4, array length ≤ 64, object keys/level ≤ 64.
   * TTS: `{ sid?: number; speed?: number; extra?: Record<string, string> }`
   */
  meta?: Record<string, JsonValue>;
}

/** Discriminated union of all pipeline text buffer info types. */
export type PipelineTextBufferInfo = OfflineTextBufferInfo | LiveTextBufferInfo;

// ========== Branded Handle Types ==========

/**
 * Branded handle for an offline text buffer.
 * Compile-time guard: only offline text buffer IDs are accepted where this type is required.
 */
export type OfflineTextBufferHandle = string & {
  readonly __brand: 'OfflineTextBufferHandle';
};

/**
 * Branded handle for a live text buffer in recording state.
 */
export type LiveTextBufferHandleRecording = string & {
  readonly __brand: 'LiveTextBufferHandleRecording';
};

/**
 * Branded handle for a live text buffer in finished state.
 */
export type LiveTextBufferHandleFinished = string & {
  readonly __brand: 'LiveTextBufferHandleFinished';
};

/** Any live text buffer handle (recording or finished). */
export type LiveTextBufferHandle =
  | LiveTextBufferHandleRecording
  | LiveTextBufferHandleFinished;

/** Any pipeline text buffer handle. */
export type PipelineTextBufferHandle =
  | OfflineTextBufferHandle
  | LiveTextBufferHandle;

// ========== Ref Types (returned by create* functions) ==========

/**
 * Strongly-typed reference returned by offline text buffer creation functions.
 * Includes both metadata and branded handle.
 */
export interface OfflineTextBufferRef {
  info: OfflineTextBufferInfo;
  bufferId: OfflineTextBufferHandle;
}

/**
 * Strongly-typed reference returned by `createEmptyLiveTextBuffer` (recording state).
 * Includes metadata, branded recording handle, and event unsubscribe.
 */
export interface LiveTextBufferRef {
  info: LiveTextBufferInfo;
  bufferId: LiveTextBufferHandleRecording;
  unsubscribeEvents: () => void;
}

/** Argument that resolves to an offline text buffer native id. */
export type OfflineTextBufferIdSource =
  | OfflineTextBufferRef
  | OfflineTextBufferHandle
  | string;

/** Argument that resolves to a live text buffer native id (recording or finished). */
export type LiveTextBufferIdSource =
  | LiveTextBufferRef
  | LiveTextBufferHandleRecording
  | LiveTextBufferHandleFinished
  | string;

/** Argument for APIs that accept any pipeline text buffer (ref, last-fetched info, handle, or raw id). */
export type PipelineTextBufferIdSource =
  | OfflineTextBufferRef
  | LiveTextBufferRef
  | PipelineTextBufferInfo
  | OfflineTextBufferHandle
  | LiveTextBufferHandleRecording
  | LiveTextBufferHandleFinished
  | string;

/** Live text buffer in `recording` state (e.g. `finalizeLiveTextBuffer` input). */
export type LiveTextBufferRecordingSource =
  | LiveTextBufferRef
  | LiveTextBufferHandleRecording
  | string;

// ========== Live Callbacks ==========

/** Source of a partial update (native can aggregate). */
export type LiveTextBufferPartialSource =
  | 'stt_stream'
  | 'kws_stream'
  | 'append'
  | 'replace'
  | 'unknown'
  | 'mixed';

/**
 * Notify-only: new partial text was written to a live buffer.
 * Pull text with `readLiveTextPartial` / `getLiveTextBufferPartialSlice`.
 */
export interface LiveTextBufferPartialEvent {
  liveBufferId: string;
  source: LiveTextBufferPartialSource;
  /** Current partial window length in UTF-16 code units. */
  utf16Length: number;
  revision: number;
}

/**
 * Live text buffer error event. Reserved: native does not send it yet (errors reject the
 * call that failed, and a pipeline reports them in its `completed` result).
 */
export interface LiveTextBufferErrorEvent {
  liveBufferId?: string;
  message: string;
}

/** Callback set for live text buffer partial/error events. */
export interface LiveTextBufferCallbacks {
  onPartial?: (event: LiveTextBufferPartialEvent) => void;
  onSegment?: (event: LiveTextBufferSegmentEvent) => void;
  onError?: (event: LiveTextBufferErrorEvent) => void;
}

export type TextSegmentationMode = 'off' | 'manual' | 'auto';

export interface TextSegmentationConfig {
  mode?: TextSegmentationMode;
  policy?: SegmentationPolicy;
}

/**
 * Notify-only: a text segment was committed to the live segment log.
 * Pull body/meta with `readLiveTextSegment` / `getLiveTextBufferSegments`.
 */
export interface LiveTextBufferSegmentEvent {
  liveBufferId: string;
  segmentIndex: number;
  totalSegments: number;
  /** Committed segment text length in UTF-16 code units. */
  utf16Length: number;
  source: LiveTextBufferPartialSource;
}

// ========== Creation Options ==========

/** Options for `createEmptyLiveTextBuffer`. */
export interface CreateEmptyLiveTextBufferOptions {
  /** Max held UTF-16 characters for partial history (ring). Default: native/SDK. */
  windowMaxChars?: number;
  /** Max committed segments retained in the live segment log. Default: 4096. */
  maxSegments?: number;
  /** Optional spooling config (default is native `mode: "on"`). */
  spooling?: TextBufferSpoolingOptions;
  /**
   * High-frequency partial text stream. When `streamEvents.partial` is omitted,
   * events are opt-in if `onPartial` is set.
   */
  streamEvents?: {
    partial?: StreamEventSpec;
  };
  /**
   * Segmentation mode for this live text buffer.
   * Default: `manual`.
   */
  segmentation?: TextSegmentationConfig;
  onPartial?: (event: LiveTextBufferPartialEvent) => void;
  onSegment?: (event: LiveTextBufferSegmentEvent) => void;
  onError?: (event: LiveTextBufferErrorEvent) => void;
}

/** Mode for creating an offline buffer from a live buffer. */
export type OfflineTextBufferFromLiveMode = 'fullIfSpooled' | 'windowSnapshot';

// ========== Error Codes ==========

export const PipelineTextErrorCode = {
  BUFFER_NOT_FOUND: 'TEXT_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'TEXT_BUFFER_KIND_MISMATCH',
  INVALID_ARGUMENT: 'TEXT_INVALID_ARGUMENT',
  INVALID_STATE: 'TEXT_INVALID_STATE',
  BUFFER_EMPTY: 'TEXT_BUFFER_EMPTY',
  ALREADY_FINALIZED: 'TEXT_ALREADY_FINALIZED',
  ALREADY_POPULATED: 'TEXT_ALREADY_POPULATED',
  SLICE_INVALID: 'TEXT_SLICE_INVALID',
  SLICE_TOO_LARGE: 'TEXT_SLICE_TOO_LARGE',
  SPOOL_UNAVAILABLE: 'TEXT_SPOOL_UNAVAILABLE',
  SPOOL_WRITE_FAILED: 'TEXT_SPOOL_WRITE_FAILED',
  SPOOL_READ_FAILED: 'TEXT_SPOOL_READ_FAILED',
  SPOOL_CORRUPTED: 'TEXT_SPOOL_CORRUPTED',
  INTERNAL_ERROR: 'TEXT_INTERNAL_ERROR',
} as const;

export type PipelineTextErrorCodeValue =
  (typeof PipelineTextErrorCode)[keyof typeof PipelineTextErrorCode];

// ========== Slice Constants ==========

export const TEXT_DEFAULT_SLICE_COUNT = 4096;
export const TEXT_MAX_SLICE_COUNT = 16384;
