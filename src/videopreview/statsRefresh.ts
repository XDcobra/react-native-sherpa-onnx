import type { VideoPreviewPlayer, VideoPreviewSnapshot } from './types';

/** Minimum gap between two native snapshot reads from progress ticks (about 4 Hz). */
export const STATS_REFRESH_INTERVAL_MS = 250;

/**
 * Fields that only a fresh native snapshot carries. Position, state and the
 * seekable range stay event-sourced.
 */
export type StatsPatch = Pick<
  VideoPreviewSnapshot,
  'stats' | 'videoAttached' | 'audio' | 'atLiveEdge'
>;

export function statsPatchFrom(s: VideoPreviewSnapshot): StatsPatch {
  return {
    stats: s.stats,
    videoAttached: s.videoAttached,
    audio: s.audio,
    atLiveEdge: s.atLiveEdge,
  };
}

/**
 * Rate-limited refetch of `player.getSnapshot()` for the fields the preview
 * events do not carry (frame counters, A/V offset, renderer readouts, attach
 * state). `request()` is for high-rate triggers such as progress ticks and
 * reads at most once per `intervalMs`; `request(true)` is for state changes,
 * seeks and view attach and reads as soon as no read is in flight. Reads never
 * overlap, a trigger during a read schedules exactly one follow-up, and
 * nothing is applied after `dispose()`.
 */
export function createStatsRefresher(
  player: Pick<VideoPreviewPlayer, 'getSnapshot'>,
  apply: (patch: StatsPatch) => void,
  intervalMs: number = STATS_REFRESH_INTERVAL_MS
): { request(immediate?: boolean): void; dispose(): void } {
  let disposed = false;
  let inFlight = false;
  let pendingAfterFlight = false;
  let pendingImmediate = false;
  let lastStartMs = Number.NEGATIVE_INFINITY;
  let timer: ReturnType<typeof setTimeout> | null = null;

  const run = () => {
    if (disposed) return;
    inFlight = true;
    lastStartMs = Date.now();
    player.getSnapshot().then(
      (s) => {
        inFlight = false;
        if (disposed) return;
        apply(statsPatchFrom(s));
        if (pendingAfterFlight) {
          const immediate = pendingImmediate;
          pendingAfterFlight = false;
          pendingImmediate = false;
          request(immediate);
        }
      },
      () => {
        // Released or failed player: keep the last values.
        inFlight = false;
        pendingAfterFlight = false;
        pendingImmediate = false;
      }
    );
  };

  const request = (immediate = false) => {
    if (disposed) return;
    if (inFlight) {
      pendingAfterFlight = true;
      pendingImmediate = pendingImmediate || immediate;
      return;
    }
    if (immediate) {
      if (timer != null) {
        clearTimeout(timer);
        timer = null;
      }
      run();
      return;
    }
    if (timer != null) return;
    const wait = Math.max(0, lastStartMs + intervalMs - Date.now());
    if (wait === 0) {
      run();
      return;
    }
    timer = setTimeout(() => {
      timer = null;
      request(false);
    }, wait);
  };

  return {
    request,
    dispose() {
      disposed = true;
      if (timer != null) clearTimeout(timer);
      timer = null;
    },
  };
}
