import type { VideoPreviewStatus } from './types';

/**
 * How far past the last reported position `smoothPosition` runs at most: wall
 * time since the report (ms), so the position moves on by at most 1 000 000 µs.
 */
export const SMOOTH_POSITION_MAX_AHEAD_MS = 1000;

/**
 * The live edge of the last progress event: when it was the edge (its
 * `nativeTimestampMs`), and whether it moved on since the event before it (a
 * recording buffer that grows).
 */
export interface LiveEdgeReport {
  /** Wall time (`Date.now()` scale, ms) at which the edge was reported. */
  atMs: number;
  growing: boolean;
}

/**
 * The status `useVideoPreviewStatus` returns. `positionAtMs` is the wall
 * time (`Date.now()`) at which `snap.positionUs` was the position: the
 * `nativeTimestampMs` of the progress event that reported it, or when another
 * event reported it. With `smoothPosition` and while `playing`, the position
 * moves on from there by the time since (playback rate 1), up to the end of
 * the clip or the live edge and at most one second past the last report.
 * While the edge of a recording buffer grows (`edge.growing`), the edge moves
 * on in real time from its report too: a producer in real time adds a frame
 * per frame interval, so that edge runs at most one frame ahead of the real
 * one, and a producer that stops makes the player hold and report `buffering`.
 *
 * useSyncExternalStore compares statuses with Object.is: the same object is
 * returned while `snap` and `now` are unchanged (`now` only moves on a frame
 * tick or an event).
 */
export function snapshotForStatusHook(
  snap: VideoPreviewStatus | null,
  positionAtMs: number,
  now: number,
  smoothPosition: boolean,
  cache: {
    base: VideoPreviewStatus | null;
    out: VideoPreviewStatus | null;
    now?: number;
  },
  edge?: LiveEdgeReport | null
): VideoPreviewStatus | null {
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
  // Wall time since the report (ms), applied to the µs timeline.
  const elapsedMs = Math.min(
    Math.max(now - positionAtMs, 0),
    SMOOTH_POSITION_MAX_AHEAD_MS
  );
  let positionUs = snap.positionUs + elapsedMs * 1000 * snap.playbackRate;
  let endUs =
    snap.liveEdgeUs ?? snap.durationUs ?? snap.seekableRange.endUs ?? null;
  if (snap.liveEdgeUs != null && snap.durationUs == null && edge?.growing) {
    endUs =
      snap.liveEdgeUs +
      Math.min(Math.max(now - edge.atMs, 0), SMOOTH_POSITION_MAX_AHEAD_MS) *
        1000;
  }
  if (endUs != null && Number.isFinite(endUs)) {
    positionUs = Math.min(positionUs, Math.max(endUs, snap.positionUs));
  }
  cache.out =
    positionUs === snap.positionUs ? snap : { ...snap, positionUs: positionUs };
  return cache.out;
}
