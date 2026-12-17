import { sdkError } from '../sdkError';
import { ImageErrorCode } from './types';
import type {
  OfflineImageBufferIdSource,
  LiveImageBufferIdSource,
  PipelineImageBufferIdSource,
} from './types';

export const OFFLINE_ID =
  /^img_off_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;

export const LIVE_ID =
  /^img_live_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;

const IMAGE_BUFFER_ID_PATTERN = new RegExp(
  `${OFFLINE_ID.source}|${LIVE_ID.source}`
);

export function resolveImageBufferId(
  source: OfflineImageBufferIdSource
): string {
  if (typeof source === 'string') return source;
  if (source && typeof source === 'object') {
    if (
      'bufferId' in source &&
      typeof (source as { bufferId: unknown }).bufferId === 'string'
    ) {
      const id = (source as { bufferId: string }).bufferId;
      return id;
    }
  }
  throw sdkError(
    ImageErrorCode.INVALID_ARGUMENT,
    `invalid ImageBuffer id source`
  );
}

/**
 * Resolve ref/handle/string to a native offline image buffer id.
 * @throws {Error} `IMAGE_INVALID_ARGUMENT` — missing or malformed `img_off_*` / `img_live_*` id.
 */
export function resolveOfflineImageBufferId(
  source: OfflineImageBufferIdSource
): string {
  const id = resolveImageBufferId(source);
  if (!OFFLINE_ID.test(id) && !LIVE_ID.test(id)) {
    throw sdkError(
      ImageErrorCode.INVALID_ARGUMENT,
      `malformed image buffer id: ${id}`
    );
  }
  return id;
}

/**
 * Resolve a live image buffer source to a native id.
 * @throws {Error} `IMAGE_INVALID_ARGUMENT` — missing or malformed `img_live_*` id.
 */
export function resolveLiveImageBufferId(
  source: LiveImageBufferIdSource
): string {
  const id = resolveImageBufferId(source as OfflineImageBufferIdSource);
  if (!LIVE_ID.test(id)) {
    throw sdkError(
      ImageErrorCode.INVALID_ARGUMENT,
      `malformed live image buffer id: ${id}`
    );
  }
  return id;
}

/**
 * Resolve an offline or live image buffer source to a native id.
 * @throws {Error} `IMAGE_INVALID_ARGUMENT` — missing or malformed `img_off_*` / `img_live_*` id.
 */
export function resolvePipelineImageBufferId(
  source: PipelineImageBufferIdSource
): string {
  const id = resolveImageBufferId(source as OfflineImageBufferIdSource);
  if (!OFFLINE_ID.test(id) && !LIVE_ID.test(id)) {
    throw sdkError(
      ImageErrorCode.INVALID_ARGUMENT,
      `malformed image buffer id: ${id}`
    );
  }
  return id;
}

export function assertImageBufferId(id: string): void {
  if (!IMAGE_BUFFER_ID_PATTERN.test(id)) {
    throw sdkError(
      ImageErrorCode.INVALID_ARGUMENT,
      `malformed image buffer id: ${id}`
    );
  }
}
