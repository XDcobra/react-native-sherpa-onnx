import { sdkError } from '../sdkError';
import { PipelineAudioErrorCode } from './types';
import type {
  OfflineAudioBufferIdSource,
  LiveAudioBufferIdSource,
  PipelineAudioBufferIdSource,
  OfflineAudioBufferRef,
  LiveAudioBufferRef,
  PipelineAudioBufferInfo,
} from './types';

const AUDIO_BUFFER_ID_PATTERN =
  /^(off|live)_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;

function createInvalidAudioBufferIdError(
  sourceName: string,
  rawValue: string
): Error {
  return sdkError(
    PipelineAudioErrorCode.INVALID_ARGUMENT,
    `${sourceName} must be a pipeline audio buffer id in the form off_<uuid> or live_<uuid>; received "${rawValue}".`
  );
}

function assertValidAudioBufferId(value: string, sourceName: string): string {
  const id = value.trim();
  if (!AUDIO_BUFFER_ID_PATTERN.test(id)) {
    throw createInvalidAudioBufferIdError(sourceName, value);
  }
  return id;
}

export function resolveOfflineAudioBufferId(
  source: OfflineAudioBufferIdSource
): string {
  if (typeof source === 'object' && source !== null && 'info' in source) {
    return assertValidAudioBufferId(
      String((source as OfflineAudioBufferRef).bufferId),
      'offline audio buffer source'
    );
  }
  return assertValidAudioBufferId(
    String(source),
    'offline audio buffer source'
  );
}

export function resolveLiveAudioBufferId(
  source: LiveAudioBufferIdSource
): string {
  if (typeof source === 'object' && source !== null && 'info' in source) {
    return assertValidAudioBufferId(
      String((source as LiveAudioBufferRef).bufferId),
      'live audio buffer source'
    );
  }
  return assertValidAudioBufferId(String(source), 'live audio buffer source');
}

/**
 * Resolve an audio buffer reference, info object, handle, or raw string to a native ID.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` for a malformed ID.
 */
export function resolvePipelineAudioBufferId(
  source: PipelineAudioBufferIdSource
): string {
  if (typeof source === 'object' && source !== null) {
    if ('info' in source) {
      return assertValidAudioBufferId(
        String((source as OfflineAudioBufferRef | LiveAudioBufferRef).bufferId),
        'pipeline audio buffer source'
      );
    }
    if ('kind' in source && 'bufferId' in source) {
      return assertValidAudioBufferId(
        String((source as PipelineAudioBufferInfo).bufferId),
        'pipeline audio buffer source'
      );
    }
  }
  return assertValidAudioBufferId(
    String(source),
    'pipeline audio buffer source'
  );
}
