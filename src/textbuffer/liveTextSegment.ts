import type { TextSegment } from '../segment/segment';
import {
  inferSegmentReasonFromSource,
  toSegmentReason,
  toSegmentSource,
} from '../segment/utils';
import type { LiveTextBufferSegmentEvent, LiveTextSegment } from './types';

/**
 * Map a notify event + pulled LiveTextSegment into a domain TextSegment
 * for feature facades that keep a rich onSegment product callback.
 */
export function liveTextNotifyToTextSegment(
  event: LiveTextBufferSegmentEvent,
  segment: LiveTextSegment,
  previousEndOffset = 0
): TextSegment {
  const rawMeta = segment.meta;
  const source = toSegmentSource(
    typeof rawMeta?.__segmentSource === 'string'
      ? rawMeta.__segmentSource
      : undefined,
    segment.source === 'append' ? 'manual' : 'segmentation_engine'
  );
  const reason = toSegmentReason(
    typeof rawMeta?.__segmentReason === 'string'
      ? rawMeta.__segmentReason
      : undefined,
    inferSegmentReasonFromSource(segment.source)
  );
  const createdAtMsRaw = rawMeta?.__segmentCreatedAtMs;
  const segmentIdRaw = rawMeta?.__segmentId;
  const langRaw = rawMeta?.__segmentLang;
  const utf16Length =
    event.utf16Length > 0 ? event.utf16Length : segment.text.length;

  return {
    segmentId:
      typeof segmentIdRaw === 'string' && segmentIdRaw.length > 0
        ? segmentIdRaw
        : `txtseg_${event.liveBufferId}_${event.segmentIndex}`,
    domain: 'text',
    startOffset: previousEndOffset,
    endOffset: previousEndOffset + utf16Length,
    reason,
    source,
    createdAtMs:
      typeof createdAtMsRaw === 'number' && Number.isFinite(createdAtMsRaw)
        ? Math.trunc(createdAtMsRaw)
        : Date.now(),
    segmentIndex: event.segmentIndex,
    text: segment.text,
    utf16Length,
    ...(Array.isArray(segment.tokens) ? { tokens: segment.tokens } : {}),
    ...(Array.isArray(segment.timestampsUs)
      ? { timestampsUs: segment.timestampsUs }
      : {}),
    ...(typeof segment.startTimeUs === 'number'
      ? { startTimeUs: segment.startTimeUs }
      : {}),
    ...(typeof langRaw === 'string' && langRaw.length > 0
      ? { lang: langRaw }
      : {}),
    ...(rawMeta ? { meta: rawMeta } : {}),
  };
}
