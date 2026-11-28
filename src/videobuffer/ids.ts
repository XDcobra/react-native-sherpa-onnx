import { sdkError } from '../sdkError';
import { VideoBufferErrorCode } from './types';
import type {
  LiveVideoBufferIdSource,
  OfflineVideoBufferIdSource,
  PipelineVideoBufferIdSource,
} from './types';

const OFFLINE_ID =
  /^vid_off_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;
const LIVE_ID =
  /^vid_live_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;

function asStringId(source: unknown, label: string): string {
  if (typeof source === 'string') {
    return source;
  }
  if (source && typeof source === 'object') {
    if (
      'bufferId' in source &&
      typeof (source as { bufferId: unknown }).bufferId === 'string'
    ) {
      return (source as { bufferId: string }).bufferId;
    }
    if ('info' in source) {
      const info = (source as { info?: { bufferId?: unknown } }).info;
      if (info && typeof info.bufferId === 'string') {
        return info.bufferId;
      }
    }
  }
  throw sdkError(VideoBufferErrorCode.INVALID_ARGUMENT, `invalid ${label}`);
}

/**
 * Resolve an offline (or finished live) video buffer id.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — missing or malformed `vid_off_*` / `vid_live_*` id.
 */
export function resolveOfflineVideoBufferId(
  source: OfflineVideoBufferIdSource
): string {
  const id = asStringId(source, 'offline video buffer');
  if (!OFFLINE_ID.test(id) && !LIVE_ID.test(id)) {
    throw sdkError(
      VideoBufferErrorCode.INVALID_ARGUMENT,
      `malformed video buffer id: ${id}`
    );
  }
  return id;
}

/**
 * Resolve a live video buffer id.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — missing or malformed `vid_live_*` id.
 */
export function resolveLiveVideoBufferId(
  source: LiveVideoBufferIdSource
): string {
  const id = asStringId(source, 'live video buffer');
  if (!LIVE_ID.test(id)) {
    throw sdkError(
      VideoBufferErrorCode.INVALID_ARGUMENT,
      `malformed live video id: ${id}`
    );
  }
  return id;
}

/**
 * Resolve an offline or live video buffer id.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — missing or malformed `vid_off_*` / `vid_live_*` id.
 */
export function resolvePipelineVideoBufferId(
  source: PipelineVideoBufferIdSource
): string {
  const id = asStringId(source, 'pipeline video buffer');
  if (!OFFLINE_ID.test(id) && !LIVE_ID.test(id)) {
    throw sdkError(
      VideoBufferErrorCode.INVALID_ARGUMENT,
      `malformed video buffer id: ${id}`
    );
  }
  return id;
}
