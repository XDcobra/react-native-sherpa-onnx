import type { VideoPreviewStatus } from '../types';
import { snapshotForStatusHook } from '../statusSnapshot';

function snap(over: Partial<VideoPreviewStatus> = {}): VideoPreviewStatus {
  return {
    playerId: 'vprev_1' as VideoPreviewStatus['playerId'],
    bufferId: 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee',
    bufferKind: 'offlineVideoBuffer',
    state: 'ready',
    positionUs: 0,
    durationUs: 5000,
    seekableRange: { startUs: 0, endUs: 5000 },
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
    const first = snap({ state: 'playing', positionUs: 100 });
    const second = snap({ state: 'paused', positionUs: 100 });
    const cache = { base: null, out: null };
    const a = snapshotForStatusHook(first, 1000, 1100, true, cache);
    const b = snapshotForStatusHook(second, 1000, 1500, true, cache);
    expect(a).toBe(first);
    expect(b).toBe(second);
    expect(b).not.toBe(a);
  });
});
