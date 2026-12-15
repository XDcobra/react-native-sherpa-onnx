import { sdkError } from '../sdkError';
import { PipelineAudioErrorCode } from './types';
import type { PipelineAudioBufferIdSource } from './types';

/**
 * The input or output audio buffer id of an offline feature run. Only the argument shape is
 * checked (a non-empty string id, or a ref / info that carries one): whether the id names an
 * offline audio buffer, another kind or nothing is the native preflight's answer
 * (`<MODULE>_BUFFER_KIND_MISMATCH` / `_BUFFER_NOT_FOUND`, common/OfflineRunCodes.h), so no prefix
 * or lookup is made here.
 */
export function resolveOfflineRunAudioBufferId(
  source: PipelineAudioBufferIdSource,
  sourceName = 'offline run audio buffer source'
): string {
  const raw =
    typeof source === 'object' && source !== null
      ? (source as { bufferId?: unknown }).bufferId
      : source;
  const id = typeof raw === 'string' ? raw.trim() : '';
  if (id.length === 0) {
    throw sdkError(
      PipelineAudioErrorCode.INVALID_ARGUMENT,
      `${sourceName} must be a non-empty pipeline audio buffer id string or a buffer ref.`
    );
  }
  return id;
}
