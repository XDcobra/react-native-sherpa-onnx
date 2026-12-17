import { sdkError } from '../sdkError';
import { PipelineSegmentErrorCode } from './types';
import type {
  OfflineSegmentBufferIdSource,
  LiveSegmentBufferIdSource,
  PipelineSegmentBufferIdSource,
  OfflineSegmentBufferRef,
  LiveSegmentBufferRef,
  PipelineSegmentBufferInfo,
} from './types';

const SEGMENT_BUFFER_ID_PATTERN =
  /^(seg_off|seg_live)_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;

export function assertValidSegmentBufferId(
  value: string,
  sourceName: string
): string {
  const id = value.trim();
  if (!SEGMENT_BUFFER_ID_PATTERN.test(id)) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName} must be a pipeline segment buffer id in the form seg_off_<uuid> or seg_live_<uuid>; received "${value}".`
    );
  }
  return id;
}

/**
 * Resolve an offline segment buffer source to a native id.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — id is not `seg_off_<uuid>` or `seg_live_<uuid>`.
 */
export function resolveOfflineSegmentBufferId(
  source: OfflineSegmentBufferIdSource
): string {
  if (typeof source === 'object' && source !== null && 'info' in source) {
    return assertValidSegmentBufferId(
      String((source as OfflineSegmentBufferRef).bufferId),
      'offline segment buffer source'
    );
  }
  return assertValidSegmentBufferId(
    String(source),
    'offline segment buffer source'
  );
}

/**
 * Resolve a live segment buffer source to a native id.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — id is not `seg_off_<uuid>` or `seg_live_<uuid>`.
 */
export function resolveLiveSegmentBufferId(
  source: LiveSegmentBufferIdSource
): string {
  if (typeof source === 'object' && source !== null && 'info' in source) {
    return assertValidSegmentBufferId(
      String((source as LiveSegmentBufferRef).bufferId),
      'live segment buffer source'
    );
  }
  return assertValidSegmentBufferId(
    String(source),
    'live segment buffer source'
  );
}

/**
 * Resolve any pipeline segment buffer source to a native id.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — id is not `seg_off_<uuid>` or `seg_live_<uuid>`.
 */
export function resolvePipelineSegmentBufferId(
  source: PipelineSegmentBufferIdSource
): string {
  if (typeof source === 'object' && source !== null) {
    if ('info' in source) {
      return assertValidSegmentBufferId(
        String(
          (source as LiveSegmentBufferRef | OfflineSegmentBufferRef).bufferId
        ),
        'pipeline segment buffer source'
      );
    }
    if ('kind' in source && 'bufferId' in source) {
      return assertValidSegmentBufferId(
        String((source as PipelineSegmentBufferInfo).bufferId),
        'pipeline segment buffer source'
      );
    }
  }
  return assertValidSegmentBufferId(
    String(source),
    'pipeline segment buffer source'
  );
}
