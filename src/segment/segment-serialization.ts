import type { Segment, SpeechSegment, TextSegment } from './segment';
import type { SegmentLink } from './segment-link';
import { validateSegment, validateSegmentLink } from './segment-validation';
import { sdkError } from '../sdkError';

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value != null && !Array.isArray(value);
}

function parseTextSegment(raw: Record<string, unknown>): TextSegment {
  return {
    segmentId: String(raw.segmentId ?? ''),
    domain: 'text',
    startOffset: Number(raw.startOffset ?? 0),
    endOffset: Number(raw.endOffset ?? 0),
    reason: raw.reason as TextSegment['reason'],
    source: raw.source as TextSegment['source'],
    createdAtMs: Number(raw.createdAtMs ?? 0),
    segmentIndex: Number(raw.segmentIndex ?? 0),
    text: String(raw.text ?? ''),
    ...(typeof raw.textTruncated === 'boolean'
      ? { textTruncated: raw.textTruncated }
      : {}),
    utf16Length: Number(raw.utf16Length ?? 0),
    ...(Array.isArray(raw.tokens) ? { tokens: raw.tokens.map(String) } : {}),
    ...(Array.isArray(raw.timestampsUs)
      ? { timestampsUs: raw.timestampsUs.map((v) => Number(v)) }
      : {}),
    ...(typeof raw.startTimeUs === 'number' && Number.isFinite(raw.startTimeUs)
      ? { startTimeUs: raw.startTimeUs }
      : {}),
    ...(typeof raw.lang === 'string' ? { lang: raw.lang } : {}),
    ...(typeof raw.emotion === 'string' ? { emotion: raw.emotion } : {}),
    ...(typeof raw.event === 'string' ? { event: raw.event } : {}),
    ...(isRecord(raw.meta) ? { meta: raw.meta } : {}),
  };
}

function parseSpeechSegment(raw: Record<string, unknown>): SpeechSegment {
  const vadInfoRaw = isRecord(raw.vadInfo) ? raw.vadInfo : undefined;
  return {
    segmentId: String(raw.segmentId ?? ''),
    domain: 'speech',
    startOffset: Number(raw.startOffset ?? 0),
    endOffset: Number(raw.endOffset ?? 0),
    reason: raw.reason as SpeechSegment['reason'],
    source: raw.source as SpeechSegment['source'],
    createdAtMs: Number(raw.createdAtMs ?? 0),
    segmentIndex: Number(raw.segmentIndex ?? 0),
    sourceAudioBufferId: String(raw.sourceAudioBufferId ?? ''),
    sampleRate: Number(raw.sampleRate ?? 0),
    durationUs: Number(raw.durationUs ?? 0),
    ...(typeof raw.confidence === 'number'
      ? { confidence: raw.confidence }
      : {}),
    ...(typeof raw.energy === 'number' ? { energy: raw.energy } : {}),
    ...(vadInfoRaw
      ? {
          vadInfo: {
            ...(typeof vadInfoRaw.engine === 'string'
              ? { engine: vadInfoRaw.engine }
              : {}),
            ...(typeof vadInfoRaw.decision === 'string'
              ? { decision: vadInfoRaw.decision }
              : {}),
            ...(typeof vadInfoRaw.score === 'number'
              ? { score: vadInfoRaw.score }
              : {}),
          },
        }
      : {}),
    ...(isRecord(raw.meta) ? { meta: raw.meta } : {}),
  };
}

export function segmentFromJson(raw: unknown): Segment {
  if (!isRecord(raw)) throw sdkError('SEGMENT_INVALID', 'expected object');
  const domain = raw.domain;
  if (domain !== 'text' && domain !== 'speech') {
    throw sdkError(
      'SEGMENT_INVALID',
      `domain must be 'text' or 'speech', got '${String(domain)}'`
    );
  }
  const parsed =
    domain === 'text' ? parseTextSegment(raw) : parseSpeechSegment(raw);
  validateSegment(parsed);
  return parsed;
}

// Copy only metadata recursively. The domain parsers already rebuild the
// typed fields (including token arrays and speech VAD information).
function copyMetadata(value: unknown, ancestors: Set<object>): unknown {
  if (
    value === null ||
    typeof value === 'string' ||
    typeof value === 'boolean' ||
    (typeof value === 'number' && Number.isFinite(value))
  ) {
    return value;
  }
  if (value instanceof Date) return value.toJSON();
  if (typeof value !== 'object') {
    throw sdkError(
      'SEGMENT_INVALID',
      `Invalid metadata value of type ${typeof value}`
    );
  }
  if (ancestors.has(value)) {
    throw sdkError('SEGMENT_INVALID', 'Circular metadata reference');
  }
  ancestors.add(value);
  try {
    if (Array.isArray(value)) {
      return Array.from(value, (item) => copyMetadata(item, ancestors));
    }
    const prototype = Object.getPrototypeOf(value);
    if (prototype !== Object.prototype && prototype !== null) {
      throw sdkError('SEGMENT_INVALID', 'Expected a plain metadata object');
    }
    return Object.fromEntries(
      Object.entries(value).map(([key, item]) => [
        key,
        copyMetadata(item, ancestors),
      ])
    );
  } finally {
    ancestors.delete(value);
  }
}

export function segmentToJson(segment: Segment): Segment {
  validateSegment(segment);
  try {
    const copy = segmentFromJson(segment);
    if (copy.meta) {
      const meta = copyMetadata(copy.meta, new Set());
      if (!isRecord(meta)) {
        throw sdkError('SEGMENT_INVALID', 'Expected a metadata object');
      }
      copy.meta = meta;
    }
    return copy;
  } catch (cause) {
    if (
      cause instanceof Error &&
      'code' in cause &&
      cause.code === 'SEGMENT_INVALID'
    ) {
      throw cause;
    }
    throw sdkError('SEGMENT_INVALID', 'segment must be JSON serializable', {
      cause,
    });
  }
}

export function segmentLinkFromJson(raw: unknown): SegmentLink {
  if (!isRecord(raw)) throw sdkError('SEGMENT_LINK_INVALID', 'expected object');
  const parsed: SegmentLink = {
    linkId: String(raw.linkId ?? ''),
    textSegmentId: String(raw.textSegmentId ?? ''),
    speechSegmentId: String(raw.speechSegmentId ?? ''),
    linkType: raw.linkType as SegmentLink['linkType'],
    ...(typeof raw.confidence === 'number'
      ? { confidence: raw.confidence }
      : {}),
    ...(isRecord(raw.meta) ? { meta: raw.meta } : {}),
  };
  validateSegmentLink(parsed);
  return parsed;
}

export function segmentLinkToJson(link: SegmentLink): SegmentLink {
  validateSegmentLink(link);
  return link;
}
