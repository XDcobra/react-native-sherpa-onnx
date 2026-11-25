import type { VideoPreviewStatus } from './types';

/**
 * useSyncExternalStore compares snapshots with Object.is. Always return the
 * same object while the event-sourced snap reference is unchanged.
 */
export function snapshotForStatusHook(
  snap: VideoPreviewStatus | null,
  _nativeTs: number,
  _now: number,
  _smoothPosition: boolean,
  cache: {
    base: VideoPreviewStatus | null;
    out: VideoPreviewStatus | null;
  }
): VideoPreviewStatus | null {
  if (!snap) {
    cache.base = null;
    cache.out = null;
    return null;
  }
  if (cache.out && cache.base === snap) {
    return cache.out;
  }
  cache.base = snap;
  cache.out = snap;
  return snap;
}
