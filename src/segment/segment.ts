/**
 * Segmentation contract: canonical segment types.
 *
 * Design intent:
 * - Segment = boundary within a single domain (text OR speech)
 * - Immutable after commit
 * - Shared across streaming and offline pipelines
 */

export type SegmentDomain = 'text' | 'speech';

export type SegmentReason =
  | 'endpoint'
  | 'punctuation'
  | 'length_limit'
  | 'vad_boundary'
  | 'energy_silence'
  | 'manual_commit'
  | 'finalize'
  | 'policy_checkpoint';

export type SegmentSource = 'segmentation_engine' | 'manual' | 'external';

export interface SegmentBase {
  segmentId: string;
  domain: SegmentDomain;
  startOffset: number;
  endOffset: number;
  reason: SegmentReason;
  source: SegmentSource;
  createdAtMs: number;
  segmentIndex: number;
}

export interface TextSegment extends SegmentBase {
  domain: 'text';
  text: string;
  /** True when event payload text was truncated by maxEventTextChars. */
  textTruncated?: boolean;
  utf16Length: number;
  tokens?: string[];
  /** Start time of each token, in µs. */
  timestampsUs?: number[];
  /** Start of the segment on the stream timeline in µs; token times are relative to it. */
  startTimeUs?: number;
  lang?: string;
  /** Emotion reported for this segment (offline STT, models that report one). */
  emotion?: string;
  /** Audio event reported for this segment (offline STT, models that report one). */
  event?: string;
  meta?: Record<string, unknown>;
}

export interface SpeechSegmentVadInfo {
  engine?: string;
  decision?: string;
  score?: number;
}

export interface SpeechSegment extends SegmentBase {
  domain: 'speech';
  sourceAudioBufferId: string;
  sampleRate: number;
  /** Length of the segment in the source audio, in µs. */
  durationUs: number;
  confidence?: number;
  energy?: number;
  vadInfo?: SpeechSegmentVadInfo;
  meta?: Record<string, unknown>;
}

export type Segment = TextSegment | SpeechSegment;

export function isTextSegment(seg: Segment): seg is TextSegment {
  return seg.domain === 'text';
}

export function isSpeechSegment(seg: Segment): seg is SpeechSegment {
  return seg.domain === 'speech';
}
