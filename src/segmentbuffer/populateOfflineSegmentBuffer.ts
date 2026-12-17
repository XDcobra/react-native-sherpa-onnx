import { TurboModuleRegistry } from 'react-native';
import type { Spec } from '../NativeSherpaOnnx';
import { sdkError } from '../sdkError';
import {
  resolveOfflineSegmentBufferId,
  resolveLiveSegmentBufferId,
} from './ids';
import { PipelineSegmentErrorCode } from './types';
import type {
  OfflineSegmentBufferIdSource,
  LiveSegmentBufferIdSource,
  OfflineSegmentBufferFromLiveMode,
} from './types';

const getNative = (): Spec =>
  TurboModuleRegistry.getEnforcing<Spec>('SherpaOnnx');

export function normalizeOfflineFromLiveMode(
  mode: OfflineSegmentBufferFromLiveMode
): OfflineSegmentBufferFromLiveMode {
  if (mode === 'fullIfSpooled' || mode === 'windowSnapshot') {
    return mode;
  }
  throw sdkError(
    PipelineSegmentErrorCode.INVALID_ARGUMENT,
    `mode must be 'fullIfSpooled' or 'windowSnapshot'; received "${String(
      mode
    )}".`
  );
}

/**
 * Fill an empty offline segment buffer from a live buffer (no-op if already populated).
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed id or invalid `mode`.
 * @throws {Error} `SEGMENT_BUFFER_NOT_FOUND` — target or live buffer was released.
 * @throws {Error} `SEGMENT_INVALID_STATE` — target is not empty or live is not snapshottable.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native populate failed.
 */
export async function populateOfflineSegmentBufferIfEmpty(
  targetBuffer: OfflineSegmentBufferIdSource,
  liveBuffer: LiveSegmentBufferIdSource,
  mode: OfflineSegmentBufferFromLiveMode = 'fullIfSpooled'
): Promise<void> {
  const targetId = resolveOfflineSegmentBufferId(targetBuffer);
  const liveId = resolveLiveSegmentBufferId(liveBuffer);
  const normalizedMode = normalizeOfflineFromLiveMode(mode);
  await getNative().populateOfflineSegmentBufferIfEmpty(
    targetId,
    liveId,
    normalizedMode
  );
}
