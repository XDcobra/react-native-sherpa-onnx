/**
 * Drives `useVideoPreviewStatus` without a React renderer: the few hooks it
 * uses are replaced by a single-instance harness that exposes the
 * `useSyncExternalStore` subscribe / getSnapshot pair.
 */
type Store = {
  subscribe: (cb: () => void) => () => void;
  getSnapshot: () => unknown;
};

const harness: { refs: { current: unknown }[]; i: number; store?: Store } = {
  refs: [],
  i: 0,
};

jest.mock('react', () => ({
  useCallback: (fn: unknown) => fn,
  useEffect: () => undefined,
  useState: (v: unknown) => [v, () => undefined],
  useRef: (v: unknown) => {
    const idx = harness.i++;
    if (!harness.refs[idx]) harness.refs[idx] = { current: v };
    return harness.refs[idx];
  },
  useSyncExternalStore: (
    subscribe: Store['subscribe'],
    getSnapshot: Store['getSnapshot']
  ) => {
    harness.store = { subscribe, getSnapshot };
    return getSnapshot();
  },
}));

jest.mock('../player', () => ({ createVideoPreviewPlayer: jest.fn() }));

import { useVideoPreviewStatus } from '../hooks';
import type {
  VideoPreviewPlayer,
  VideoPreviewSnapshot,
  VideoPreviewEventType,
} from '../types';

function stats(framesRendered = 0, framesDropped = 0, avOffsetMs = 0) {
  return { framesRendered, framesDropped, audioUnderruns: 0, avOffsetMs };
}

function snap(over: Partial<VideoPreviewSnapshot> = {}): VideoPreviewSnapshot {
  return {
    playerId: 'vprev_1' as VideoPreviewSnapshot['playerId'],
    bufferId: 'vid_off_x',
    bufferKind: 'offlineVideoBuffer',
    state: 'ready',
    positionMs: 0,
    durationMs: 5000,
    seekableRange: { startMs: 0, endMs: 5000 },
    liveEdgeMs: null,
    atLiveEdge: false,
    playbackRate: 1,
    videoAttached: false,
    audio: { status: 'off' },
    stats: stats(),
    ...over,
  };
}

function fakePlayer(initial: VideoPreviewSnapshot) {
  const listeners = new Map<string, Set<(e: unknown) => void>>();
  let current = initial;
  const getSnapshot = jest.fn(async () => current);
  const player = {
    playerId: initial.playerId,
    initialSnapshot: initial,
    getSnapshot,
    addListener: (type: VideoPreviewEventType, cb: (e: unknown) => void) => {
      if (!listeners.has(type)) listeners.set(type, new Set());
      listeners.get(type)!.add(cb);
      return () => listeners.get(type)!.delete(cb);
    },
  } as unknown as VideoPreviewPlayer;
  return {
    player,
    getSnapshot,
    setNative: (s: VideoPreviewSnapshot) => {
      current = s;
    },
    emit: (type: string, e: unknown = {}) => {
      for (const cb of [...(listeners.get(type) ?? [])]) cb(e);
    },
    listenerCount: () =>
      [...listeners.values()].reduce((n, s) => n + s.size, 0),
  };
}

function mount(player: VideoPreviewPlayer, smoothPosition = false) {
  harness.i = 0;
  // eslint-disable-next-line react-hooks/rules-of-hooks
  useVideoPreviewStatus(
    player,
    smoothPosition ? { smoothPosition } : undefined
  );
  const store = harness.store!;
  const onChange = jest.fn();
  const unsub = store.subscribe(onChange);
  return {
    read: () => store.getSnapshot() as VideoPreviewSnapshot,
    onChange,
    unsub,
  };
}

const flush = async () => {
  for (let i = 0; i < 5; i++) await Promise.resolve();
};

const progress = (positionMs: number) => ({
  positionMs,
  seekableRange: { startMs: 0, endMs: 5000 },
  liveEdgeMs: null,
});

describe('useVideoPreviewStatus stats refresh', () => {
  beforeEach(() => {
    harness.refs = [];
    harness.i = 0;
    jest.useFakeTimers();
  });
  afterEach(() => {
    jest.useRealTimers();
  });

  it('picks up stats that changed after the initial snapshot (view attached)', async () => {
    const f = fakePlayer(snap());
    const m = mount(f.player);
    expect(m.read().stats.framesRendered).toBe(0);
    f.setNative(snap({ videoAttached: true, stats: stats(30, 2, 12) }));
    f.emit('firstFrameRendered', { positionMs: 0 });
    await flush();
    const s = m.read();
    expect(s.stats.framesRendered).toBe(30);
    expect(s.stats.framesDropped).toBe(2);
    expect(s.stats.avOffsetMs).toBe(12);
    expect(s.videoAttached).toBe(true);
    expect(m.onChange).toHaveBeenCalled();
  });

  it('refreshes stats on progress ticks, at most about 4 times per second', async () => {
    const f = fakePlayer(snap());
    const m = mount(f.player);
    await flush();
    f.getSnapshot.mockClear();
    let frames = 0;
    for (let t = 0; t < 2000; t += 50) {
      frames += 3;
      f.setNative(snap({ stats: stats(frames) }));
      f.emit('progress', progress(t));
      jest.advanceTimersByTime(50);
      await flush();
    }
    expect(f.getSnapshot.mock.calls.length).toBeGreaterThan(3);
    expect(f.getSnapshot.mock.calls.length).toBeLessThanOrEqual(10);
    expect(m.read().stats.framesRendered).toBeGreaterThan(60);
    expect(m.read().positionMs).toBe(1950);
  });

  it('reads right away on state change and keeps event-sourced position', async () => {
    const f = fakePlayer(snap());
    const m = mount(f.player);
    await flush();
    f.setNative(snap({ state: 'ended', stats: stats(99, 1) }));
    f.emit('stateChanged', {
      state: 'ended',
      previousState: 'playing',
      positionMs: 4000,
    });
    await flush();
    expect(m.read().stats.framesRendered).toBe(99);
    expect(m.read().positionMs).toBe(4000);
  });

  it('does not re-render when the fetched stats are unchanged', async () => {
    const f = fakePlayer(snap());
    const m = mount(f.player);
    await flush();
    const before = m.read();
    m.onChange.mockClear();
    f.emit('seekCompleted', { result: undefined });
    await flush();
    expect(m.read()).toBe(before);
    expect(m.onChange).not.toHaveBeenCalled();
  });

  it('stops reading and listening after unsubscribe', async () => {
    const f = fakePlayer(snap());
    const m = mount(f.player);
    await flush();
    m.unsub();
    expect(f.listenerCount()).toBe(0);
    f.getSnapshot.mockClear();
    jest.advanceTimersByTime(5000);
    await flush();
    expect(f.getSnapshot).not.toHaveBeenCalled();
  });

  it('ignores a snapshot read that finishes after unsubscribe', async () => {
    const f = fakePlayer(snap());
    let resolve!: (s: VideoPreviewSnapshot) => void;
    f.getSnapshot.mockImplementation(
      () => new Promise<VideoPreviewSnapshot>((r) => (resolve = r))
    );
    const m = mount(f.player);
    const before = m.read();
    m.unsub();
    resolve(snap({ stats: stats(5) }));
    await flush();
    expect(m.read()).toBe(before);
  });
});

describe('useVideoPreviewStatus smoothPosition', () => {
  let frames: Array<() => void> = [];
  const runFrame = () => {
    const due = frames;
    frames = [];
    for (const cb of due) cb();
  };
  beforeEach(() => {
    harness.refs = [];
    harness.i = 0;
    frames = [];
    jest.useFakeTimers();
    jest.setSystemTime(10_000);
    (globalThis as { requestAnimationFrame?: unknown }).requestAnimationFrame =
      (cb: () => void) => {
        frames.push(cb);
        return frames.length;
      };
    (globalThis as { cancelAnimationFrame?: unknown }).cancelAnimationFrame =
      () => {
        frames = [];
      };
  });
  afterEach(() => {
    jest.useRealTimers();
    delete (globalThis as { requestAnimationFrame?: unknown })
      .requestAnimationFrame;
    delete (globalThis as { cancelAnimationFrame?: unknown })
      .cancelAnimationFrame;
  });

  it('moves the position on each frame from the native time of the last progress', async () => {
    const f = fakePlayer(snap({ state: 'playing', positionMs: 0 }));
    const m = mount(f.player, true);
    await flush();
    f.emit('progress', { ...progress(1000), nativeTimestampMs: 9_950 });
    await flush();
    f.getSnapshot.mockClear();
    m.onChange.mockClear();
    jest.setSystemTime(10_100);
    runFrame();
    expect(m.read().positionMs).toBe(1150);
    expect(m.onChange).toHaveBeenCalled();
    jest.setSystemTime(10_200);
    runFrame();
    expect(m.read().positionMs).toBe(1250);
    // Frames do not read the native snapshot.
    expect(f.getSnapshot).not.toHaveBeenCalled();
  });

  it('holds the reported position while paused and stops ticking', async () => {
    const f = fakePlayer(snap({ state: 'playing', positionMs: 0 }));
    const m = mount(f.player, true);
    await flush();
    f.emit('stateChanged', {
      state: 'paused',
      previousState: 'playing',
      positionMs: 2000,
    });
    await flush();
    jest.setSystemTime(10_500);
    runFrame();
    expect(m.read().positionMs).toBe(2000);
    expect(frames.length).toBe(0);
  });

  it('a stats refresh does not move the base time of the position', async () => {
    const f = fakePlayer(snap({ state: 'playing', positionMs: 0 }));
    const m = mount(f.player, true);
    await flush();
    f.emit('progress', { ...progress(1000), nativeTimestampMs: 10_000 });
    jest.setSystemTime(10_300);
    f.setNative(snap({ state: 'playing', stats: stats(42) }));
    f.emit('firstFrameRendered', { positionMs: 1000 });
    await flush();
    runFrame();
    expect(m.read().stats.framesRendered).toBe(42);
    // firstFrameRendered reports 1000 at 10_300: 1000 + 0.
    expect(m.read().positionMs).toBe(1000);
    jest.setSystemTime(10_400);
    runFrame();
    expect(m.read().positionMs).toBe(1100);
  });

  it('glides near the edge of a growing live buffer instead of stepping', async () => {
    // A preview 50 ms behind a recording buffer that grows in real time:
    // progress every 250 ms reports the position and the edge. Between the
    // events the edge moves on, and the position with it.
    const recording = {
      state: 'playing' as const,
      bufferKind: 'liveVideoBuffer' as const,
      durationMs: null,
      positionMs: 0,
      liveEdgeMs: 50,
      seekableRange: { startMs: 0, endMs: 50 },
    };
    const f = fakePlayer(snap(recording));
    const m = mount(f.player, true);
    await flush();
    const liveProgress = (positionMs: number, at: number) => ({
      positionMs,
      seekableRange: { startMs: 0, endMs: positionMs + 50 },
      liveEdgeMs: positionMs + 50,
      nativeTimestampMs: at,
    });
    f.emit('progress', liveProgress(1000, 10_000));
    f.emit('progress', liveProgress(1250, 10_250));
    await flush();
    const seen: number[] = [];
    for (const t of [10_270, 10_300, 10_400, 10_490]) {
      jest.setSystemTime(t);
      runFrame();
      seen.push(m.read().positionMs);
    }
    // 1250 + the time since; the old clamp to the reported edge stopped at 1300.
    expect(seen).toEqual([1270, 1300, 1400, 1490]);
  });

  it('stops ticking after unsubscribe', async () => {
    const f = fakePlayer(snap({ state: 'playing', positionMs: 0 }));
    const m = mount(f.player, true);
    await flush();
    runFrame();
    m.unsub();
    runFrame();
    expect(frames.length).toBe(0);
  });

  it('without smoothPosition the position only moves with events', async () => {
    const f = fakePlayer(snap({ state: 'playing', positionMs: 0 }));
    const m = mount(f.player);
    await flush();
    f.emit('progress', { ...progress(1000), nativeTimestampMs: 9_950 });
    jest.setSystemTime(10_300);
    runFrame();
    expect(m.read().positionMs).toBe(1000);
    expect(frames.length).toBe(0);
  });
});
