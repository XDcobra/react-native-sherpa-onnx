import type { VideoPreviewSnapshot } from './types';

/** How far past the last reported position `smoothPosition` runs at most. */
export const SMOOTH_POSITION_MAX_AHEAD_MS = 1000;

/**
 * The live edge of the last progress event: when it was the edge (its
 * `nativeTimestampMs`), and whether it moved on since the event before it (a
 * recording buffer that grows).
 */
export interface LiveEdgeReport {
  atMs: number;
  growing: boolean;
}

/**
 * The snapshot `useVideoPreviewStatus` returns. `positionAtMs` is the wall
 * time (`Date.now()`) at which `snap.positionMs` was the position: the
 * `nativeTimestampMs` of the progress event that reported it, or when another
 * event reported it. With `smoothPosition` and while `playing`, the position
 * moves on from there by the time since (playback rate 1), up to the end of
 * the clip or the live edge and at most one second past the last report.
 * While the edge of a recording buffer grows (`edge.growing`), the edge moves
 * on in real time from its report too: a producer in real time adds a frame
 * per frame interval, so that edge runs at most one frame ahead of the real
 * one, and a producer that stops makes the player hold and report `buffering`.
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
  },
  edge?: LiveEdgeReport | null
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
  let endMs =
    snap.liveEdgeMs ?? snap.durationMs ?? snap.seekableRange.endMs ?? null;
  if (snap.liveEdgeMs != null && snap.durationMs == null && edge?.growing) {
    endMs =
      snap.liveEdgeMs +
      Math.min(Math.max(now - edge.atMs, 0), SMOOTH_POSITION_MAX_AHEAD_MS);
  }
  if (endMs != null && Number.isFinite(endMs)) {
    positionMs = Math.min(positionMs, Math.max(endMs, snap.positionMs));
  }
  cache.out =
    positionMs === snap.positionMs ? snap : { ...snap, positionMs: positionMs };
  return cache.out;
}
