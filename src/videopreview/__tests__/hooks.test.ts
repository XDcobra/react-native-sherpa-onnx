import type { VideoPreviewStatus } from '../types';
import { snapshotForStatusHook } from '../statusSnapshot';

function snap(over: Partial<VideoPreviewStatus> = {}): VideoPreviewStatus {
  return {
    playerId: 'vprev_1' as VideoPreviewStatus['playerId'],
    bufferId: 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee',
    bufferKind: 'offlineVideoBuffer',
    state: 'ready',
    positionUs: 0,
    durationUs: 5_000_000,
    seekableRange: { startUs: 0, endUs: 5_000_000 },
    liveEdgeUs: null,
    atLiveEdge: false,
    playbackRate: 1,
    videoAttached: false,
    videoSize: null,
    audio: { status: 'playing', codec: 'aac', sampleRate: 48000, channels: 2 },
    stats: {
      framesRendered: 0,
      framesDropped: 0,
      audioUnderruns: 0,
      avOffsetMs: 0,
      renderer: null,
      sync: null,
    },
    composition: null,
    ...over,
  };
}

describe('snapshotForStatusHook', () => {
  it('returns the same object on repeated getStatus calls', () => {
    const base = snap({ state: 'paused', positionUs: 1200 });
    const cache = { base: null, out: null };
    const a = snapshotForStatusHook(base, 0, 10_000, true, cache);
    const b = snapshotForStatusHook(base, 0, 10_016, true, cache);
    expect(a).toBe(base);
    expect(b).toBe(a);
  });

  it('returns a new identity when the event-sourced snap reference changes', () => {
    const first = snap({ state: 'paused', positionUs: 100 });
    const second = snap({ state: 'ready', positionUs: 100 });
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
  s: VideoPreviewStatus,
  positionAtMs: number,
  now: number,
  cache: Parameters<typeof snapshotForStatusHook>[4],
  on = true
): VideoPreviewStatus {
  return snapshotForStatusHook(s, positionAtMs, now, on, cache)!;
}

describe('snapshotForStatusHook smoothPosition', () => {
  it('moves the position on by the time since it was reported while playing', () => {
    const base = snap({ state: 'playing', positionUs: 1_000_000 });
    const cache = { base: null, out: null };
    expect(smooth(base, 5000, 5120, cache).positionUs).toBe(1_120_000);
    expect(smooth(base, 5000, 5250, cache).positionUs).toBe(1_250_000);
  });

  it('returns the same object until the next frame tick', () => {
    const base = snap({ state: 'playing', positionUs: 1_000_000 });
    const cache = { base: null, out: null };
    const a = smooth(base, 5000, 5100, cache);
    expect(smooth(base, 5000, 5100, cache)).toBe(a);
    expect(a).not.toBe(base);
    expect(a.stats).toBe(base.stats);
  });

  it('does not interpolate when off, paused, seeking or buffering', () => {
    const cache = { base: null, out: null };
    const playing = snap({ state: 'playing', positionUs: 1_000_000 });
    expect(smooth(playing, 5000, 5300, cache, false)).toBe(playing);
    for (const state of ['paused', 'seeking', 'buffering', 'ended'] as const) {
      const s = snap({ state, positionUs: 1_000_000 });
      expect(smooth(s, 5000, 5300, cache).positionUs).toBe(1_000_000);
    }
  });

  it('stops at the end of the clip and at the live edge', () => {
    const cache = { base: null, out: null };
    const nearEnd = snap({ state: 'playing', positionUs: 4_950_000 });
    expect(smooth(nearEnd, 5000, 5300, cache).positionUs).toBe(5_000_000);
    const live = snap({
      state: 'playing',
      positionUs: 7_900_000,
      durationUs: null,
      liveEdgeUs: 8_000_000,
      seekableRange: { startUs: 0, endUs: 8_000_000 },
    });
    expect(smooth(live, 5000, 5400, cache).positionUs).toBe(8_000_000);
  });

  it('glides on near the edge of a recording buffer that grows', () => {
    // Following 50 ms behind a producer in real time: the edge moves on with
    // the clock between progress events, so the position does not stop at the
    // last reported edge and jump at the next event.
    const live = snap({
      state: 'playing',
      positionUs: 7_950_000,
      durationUs: null,
      liveEdgeUs: 8_000_000,
      seekableRange: { startUs: 0, endUs: 8_000_000 },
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
        )!.positionUs
    );
    expect(positions).toEqual([7_970_000, 8_050_000, 8_150_000, 8_190_000]);
  });

  it('stops at the edge of a recording buffer that does not grow', () => {
    const live = snap({
      state: 'playing',
      positionUs: 7_950_000,
      durationUs: null,
      liveEdgeUs: 8_000_000,
      seekableRange: { startUs: 0, endUs: 8_000_000 },
    });
    const cache = { base: null, out: null };
    const still = { atMs: 5000, growing: false };
    expect(
      snapshotForStatusHook(live, 5000, 5200, true, cache, still)!.positionUs
    ).toBe(8_000_000);
  });

  it('runs at most one second past the last report', () => {
    const cache = { base: null, out: null };
    const s = snap({
      state: 'playing',
      positionUs: 1_000_000,
      durationUs: 60_000_000,
    });
    expect(smooth(s, 5000, 9000, cache).positionUs).toBe(2_000_000);
  });

  it('never goes back before the reported position', () => {
    const cache = { base: null, out: null };
    const s = snap({ state: 'playing', positionUs: 1_000_000 });
    expect(smooth(s, 5000, 4990, cache).positionUs).toBe(1_000_000);
  });
});
