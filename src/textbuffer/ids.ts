import { sdkError } from '../sdkError';
import { PipelineTextErrorCode } from './types';
import type {
  OfflineTextBufferIdSource,
  LiveTextBufferIdSource,
  PipelineTextBufferIdSource,
  OfflineTextBufferRef,
  LiveTextBufferRef,
  PipelineTextBufferInfo,
} from './types';

const TEXT_BUFFER_ID_PATTERN =
  /^(txt_off|txt_live)_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;

function createInvalidTextBufferIdError(
  sourceName: string,
  rawValue: string
): Error {
  return sdkError(
    PipelineTextErrorCode.INVALID_ARGUMENT,
    `${sourceName} must be a pipeline text buffer id in the form txt_off_<uuid> or txt_live_<uuid>; received "${rawValue}".`
  );
}

function assertValidTextBufferId(value: string, sourceName: string): string {
  const id = value.trim();
  if (!TEXT_BUFFER_ID_PATTERN.test(id)) {
    throw createInvalidTextBufferIdError(sourceName, value);
  }
  return id;
}

export function resolveOfflineTextBufferId(
  source: OfflineTextBufferIdSource
): string {
  if (typeof source === 'object' && source !== null && 'info' in source) {
    return assertValidTextBufferId(
      String((source as OfflineTextBufferRef).bufferId),
      'offline text buffer source'
    );
  }
  return assertValidTextBufferId(String(source), 'offline text buffer source');
}

export function resolveLiveTextBufferId(
  source: LiveTextBufferIdSource
): string {
  if (typeof source === 'object' && source !== null && 'info' in source) {
    return assertValidTextBufferId(
      String((source as LiveTextBufferRef).bufferId),
      'live text buffer source'
    );
  }
  return assertValidTextBufferId(String(source), 'live text buffer source');
}

/**
 * Resolve a text buffer reference, info object, handle, or raw string to a native ID.
 * @throws {Error} `TEXT_INVALID_ARGUMENT` for a malformed ID.
 */
export function resolvePipelineTextBufferId(
  source: PipelineTextBufferIdSource
): string {
  if (typeof source === 'object' && source !== null) {
    if ('info' in source) {
      return assertValidTextBufferId(
        String((source as OfflineTextBufferRef | LiveTextBufferRef).bufferId),
        'pipeline text buffer source'
      );
    }
    if ('kind' in source && 'bufferId' in source) {
      return assertValidTextBufferId(
        String((source as PipelineTextBufferInfo).bufferId),
        'pipeline text buffer source'
      );
    }
  }
  return assertValidTextBufferId(String(source), 'pipeline text buffer source');
}
