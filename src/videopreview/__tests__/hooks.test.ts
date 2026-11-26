import type { VideoPreviewSnapshot } from '../types';
import { snapshotForStatusHook } from '../statusSnapshot';

function snap(over: Partial<VideoPreviewSnapshot> = {}): VideoPreviewSnapshot {
  return {
    playerId: 'vprev_1' as VideoPreviewSnapshot['playerId'],
    bufferId: 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee',
    bufferKind: 'offlineVideoBuffer',
    state: 'ready',
    positionMs: 0,
    durationMs: 5000,
    seekableRange: { startMs: 0, endMs: 5000 },
    liveEdgeMs: null,
    atLiveEdge: false,
    playbackRate: 1,
    videoAttached: false,
    audio: { status: 'playing', codec: 'aac', sampleRate: 48000, channels: 2 },
    stats: {
      framesRendered: 0,
      framesDropped: 0,
      audioUnderruns: 0,
      avOffsetMs: 0,
    },
    ...over,
  };
}

describe('snapshotForStatusHook', () => {
  it('returns the same object on repeated getSnapshot calls', () => {
    const base = snap({ state: 'paused', positionMs: 1200 });
    const cache = { base: null, out: null };
    const a = snapshotForStatusHook(base, 0, 10_000, true, cache);
    const b = snapshotForStatusHook(base, 0, 10_016, true, cache);
    expect(a).toBe(base);
    expect(b).toBe(a);
  });

  it('returns a new identity when the event-sourced snap reference changes', () => {
    const first = snap({ state: 'paused', positionMs: 100 });
    const second = snap({ state: 'ready', positionMs: 100 });
    const cache = { base: null, out: null };
    const a = snapshotForStatusHook(first, 1000, 1100, true, cache);
    const b = snapshotForStatusHook(second, 1000, 1500, true, cache);
    expect(a).toBe(first);
    expect(b).toBe(second);
    expect(b).not.toBe(a);
  });
});

/** The hook's snapshot of a non-null `s` (smoothPosition on). */
function smooth(
  s: VideoPreviewSnapshot,
  positionAtMs: number,
  now: number,
  cache: Parameters<typeof snapshotForStatusHook>[4],
  on = true
): VideoPreviewSnapshot {
  return snapshotForStatusHook(s, positionAtMs, now, on, cache)!;
}

describe('snapshotForStatusHook smoothPosition', () => {
  it('moves the position on by the time since it was reported while playing', () => {
    const base = snap({ state: 'playing', positionMs: 1000 });
    const cache = { base: null, out: null };
    expect(smooth(base, 5000, 5120, cache).positionMs).toBe(1120);
    expect(smooth(base, 5000, 5250, cache).positionMs).toBe(1250);
  });

  it('returns the same object until the next frame tick', () => {
    const base = snap({ state: 'playing', positionMs: 1000 });
    const cache = { base: null, out: null };
    const a = smooth(base, 5000, 5100, cache);
    expect(smooth(base, 5000, 5100, cache)).toBe(a);
    expect(a).not.toBe(base);
    expect(a.stats).toBe(base.stats);
  });

  it('does not interpolate when off, paused, seeking or buffering', () => {
    const cache = { base: null, out: null };
    const playing = snap({ state: 'playing', positionMs: 1000 });
    expect(smooth(playing, 5000, 5300, cache, false)).toBe(playing);
    for (const state of ['paused', 'seeking', 'buffering', 'ended'] as const) {
      const s = snap({ state, positionMs: 1000 });
      expect(smooth(s, 5000, 5300, cache).positionMs).toBe(1000);
    }
  });

  it('stops at the end of the clip and at the live edge', () => {
    const cache = { base: null, out: null };
    const nearEnd = snap({ state: 'playing', positionMs: 4950 });
    expect(smooth(nearEnd, 5000, 5300, cache).positionMs).toBe(5000);
    const live = snap({
      state: 'playing',
      positionMs: 7900,
      durationMs: null,
      liveEdgeMs: 8000,
      seekableRange: { startMs: 0, endMs: 8000 },
    });
    expect(smooth(live, 5000, 5400, cache).positionMs).toBe(8000);
  });

  it('glides on near the edge of a recording buffer that grows', () => {
    // Following 50 ms behind a producer in real time: the edge moves on with
    // the clock between progress events, so the position does not stop at the
    // last reported edge and jump at the next event.
    const live = snap({
      state: 'playing',
      positionMs: 7950,
      durationMs: null,
      liveEdgeMs: 8000,
      seekableRange: { startMs: 0, endMs: 8000 },
    });
    const edge = { atMs: 5000, growing: true };
    const positions = [5020, 5100, 5200, 5240].map(
      (now) =>
        snapshotForStatusHook(
          live,
          5000,
          now,
          true,
          { base: null, out: null },
          edge
        )!.positionMs
    );
    expect(positions).toEqual([7970, 8050, 8150, 8190]);
  });

  it('stops at the edge of a recording buffer that does not grow', () => {
    const live = snap({
      state: 'playing',
      positionMs: 7950,
      durationMs: null,
      liveEdgeMs: 8000,
      seekableRange: { startMs: 0, endMs: 8000 },
    });
    const cache = { base: null, out: null };
    const still = { atMs: 5000, growing: false };
    expect(
      snapshotForStatusHook(live, 5000, 5200, true, cache, still)!.positionMs
    ).toBe(8000);
  });

  it('runs at most one second past the last report', () => {
    const cache = { base: null, out: null };
    const s = snap({ state: 'playing', positionMs: 1000, durationMs: 60000 });
    expect(smooth(s, 5000, 9000, cache).positionMs).toBe(2000);
  });

  it('never goes back before the reported position', () => {
    const cache = { base: null, out: null };
    const s = snap({ state: 'playing', positionMs: 1000 });
    expect(smooth(s, 5000, 4990, cache).positionMs).toBe(1000);
  });
});
