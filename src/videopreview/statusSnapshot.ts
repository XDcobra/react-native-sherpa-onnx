import type { VideoPreviewSnapshot } from './types';

/** How far past the last reported position `smoothPosition` runs at most. */
export const SMOOTH_POSITION_MAX_AHEAD_MS = 1000;

/**
 * The snapshot `useVideoPreviewStatus` returns. `positionAtMs` is the wall
 * time (`Date.now()`) at which `snap.positionMs` was the position: the
 * `nativeTimestampMs` of the progress event that reported it, or when another
 * event reported it. With `smoothPosition` and while `playing`, the position
 * moves on from there by the time since (playback rate 1), up to the end of
 * the clip or the live edge and at most one second past the last report.
 *
 * useSyncExternalStore compares snapshots with Object.is: the same object is
 * returned while `snap` and `now` are unchanged (`now` only moves on a frame
 * tick or an event).
 */
export function snapshotForStatusHook(
  snap: VideoPreviewSnapshot | null,
  positionAtMs: number,
  now: number,
  smoothPosition: boolean,
  cache: {
    base: VideoPreviewSnapshot | null;
    out: VideoPreviewSnapshot | null;
    now?: number;
  }
): VideoPreviewSnapshot | null {
  if (!snap) {
    cache.base = null;
    cache.out = null;
    return null;
  }
  const smooth = smoothPosition && snap.state === 'playing';
  if (cache.out && cache.base === snap && (!smooth || cache.now === now)) {
    return cache.out;
  }
  cache.base = snap;
  cache.now = now;
  if (!smooth) {
    cache.out = snap;
    return snap;
  }
  const elapsed = Math.min(
    Math.max(now - positionAtMs, 0),
    SMOOTH_POSITION_MAX_AHEAD_MS
  );
  let positionMs = snap.positionMs + elapsed * snap.playbackRate;
  const endMs =
    snap.liveEdgeMs ?? snap.durationMs ?? snap.seekableRange.endMs ?? null;
  if (endMs != null && Number.isFinite(endMs)) {
    positionMs = Math.min(positionMs, Math.max(endMs, snap.positionMs));
  }
  cache.out =
    positionMs === snap.positionMs ? snap : { ...snap, positionMs: positionMs };
  return cache.out;
}
