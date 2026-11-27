/**
 * Drives `useVideoPreviewStatus` without a React renderer: the few hooks it
 * uses are replaced by a single-instance harness that exposes the
 * `useSyncExternalStore` subscribe / getStatus pair.
 */
type Store = {
  subscribe: (cb: () => void) => () => void;
  getStatus: () => unknown;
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
    getStatus: Store['getStatus']
  ) => {
    harness.store = { subscribe, getStatus };
    return getStatus();
  },
}));

jest.mock('../player', () => ({ createVideoPreviewPlayer: jest.fn() }));

import { useVideoPreviewStatus } from '../hooks';
import type {
  VideoPreviewPlayer,
  VideoPreviewStatus,
  VideoPreviewEventType,
} from '../types';

function stats(
  framesRendered = 0,
  framesDropped = 0,
  avOffsetMs = 0
): VideoPreviewStatus['stats'] {
  return {
    framesRendered,
    framesDropped,
    audioUnderruns: 0,
    avOffsetMs,
    renderer: null,
    sync: null,
  };
}

function rendererStats(
  framesPresented: number
): NonNullable<VideoPreviewStatus['stats']['renderer']> {
  return {
    kind: 'compositor',
    requested: 'auto',
    fps: 30,
    framesPresented,
    framesDropped: 0,
    prerollSkipped: 0,
    gpuMsPerFrame: 1.5,
    renderMsPerFrame: 2.5,
    bindMsPerFrame: 0.5,
    gpu: 'gles3 test',
    decoders: [],
    canvas: { width: 1280, height: 720 },
    view: { width: 640, height: 360 },
    fellBack: false,
    dynamicRange: 'sdr',
    dynamicRangeReason: 'the clip is SDR',
  };
}

function snap(over: Partial<VideoPreviewStatus> = {}): VideoPreviewStatus {
  return {
    playerId: 'vprev_1' as VideoPreviewStatus['playerId'],
    bufferId: 'vid_off_x',
    bufferKind: 'offlineVideoBuffer',
    state: 'ready',
    positionUs: 0,
    durationUs: 5_000_000,
    seekableRange: { startUs: 0, endUs: 5_000_000 },
    liveEdgeUs: null,
    atLiveEdge: false,
    playbackRate: 1,
    videoAttached: false,
    audio: { status: 'off' },
    stats: stats(),
    videoSize: null,
    composition: null,
    ...over,
  };
}

function fakePlayer(initial: VideoPreviewStatus) {
  const listeners = new Map<string, Set<(e: unknown) => void>>();
  let current = initial;
  const getStatus = jest.fn(async () => current);
  const player = {
    playerId: initial.playerId,
    initialStatus: initial,
    getStatus,
    addListener: (type: VideoPreviewEventType, cb: (e: unknown) => void) => {
      if (!listeners.has(type)) listeners.set(type, new Set());
      listeners.get(type)!.add(cb);
      return () => listeners.get(type)!.delete(cb);
    },
  } as unknown as VideoPreviewPlayer;
  return {
    player,
    getStatus,
    setNative: (s: VideoPreviewStatus) => {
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
    read: () => store.getStatus() as VideoPreviewStatus,
    onChange,
    unsub,
  };
}

const flush = async () => {
  for (let i = 0; i < 5; i++) await Promise.resolve();
};

const progress = (positionUs: number) => ({
  positionUs,
  seekableRange: { startUs: 0, endUs: 5_000_000 },
  liveEdgeUs: null,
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
    f.emit('firstFrameRendered', { positionUs: 0 });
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
    f.getStatus.mockClear();
    let frames = 0;
    for (let t = 0; t < 2000; t += 50) {
      frames += 3;
      f.setNative(snap({ stats: stats(frames) }));
      f.emit('progress', progress(t));
      jest.advanceTimersByTime(50);
      await flush();
    }
    expect(f.getStatus.mock.calls.length).toBeGreaterThan(3);
    expect(f.getStatus.mock.calls.length).toBeLessThanOrEqual(10);
    expect(m.read().stats.framesRendered).toBeGreaterThan(60);
    expect(m.read().positionUs).toBe(1950);
  });

  it('carries the renderer readout and the A/V sync of a composition', async () => {
    const f = fakePlayer(snap());
    const m = mount(f.player);
    await flush();
    const sync = {
      offsetMs: 4,
      windowMaxAbsMs: 9,
      meanMs: 3,
      maxAbsMs: 12,
      driftMsPerMin: 0.5,
      frames: 90,
      frameMs: 33.3,
    };
    f.setNative(
      snap({
        videoAttached: true,
        stats: { ...stats(90), renderer: rendererStats(90), sync },
      })
    );
    f.emit('firstFrameRendered', { positionUs: 0 });
    await flush();
    expect(m.read().stats.renderer?.framesPresented).toBe(90);
    expect(m.read().stats.renderer?.gpu).toBe('gles3 test');
    expect(m.read().stats.sync).toEqual(sync);
    // A later readout replaces it (a change only in the renderer counts).
    f.setNative(
      snap({
        videoAttached: true,
        stats: { ...stats(90), renderer: rendererStats(120), sync },
      })
    );
    f.emit('seekCompleted', { result: undefined });
    await flush();
    expect(m.read().stats.renderer?.framesPresented).toBe(120);
  });

  it('reads right away on state change and keeps event-sourced position', async () => {
    const f = fakePlayer(snap());
    const m = mount(f.player);
    await flush();
    f.setNative(snap({ state: 'ended', stats: stats(99, 1) }));
    f.emit('stateChanged', {
      state: 'ended',
      previousState: 'playing',
      positionUs: 4000,
    });
    await flush();
    expect(m.read().stats.framesRendered).toBe(99);
    expect(m.read().positionUs).toBe(4000);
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
    f.getStatus.mockClear();
    jest.advanceTimersByTime(5000);
    await flush();
    expect(f.getStatus).not.toHaveBeenCalled();
  });

  it('ignores a snapshot read that finishes after unsubscribe', async () => {
    const f = fakePlayer(snap());
    let resolve!: (s: VideoPreviewStatus) => void;
    f.getStatus.mockImplementation(
      () => new Promise<VideoPreviewStatus>((r) => (resolve = r))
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
    const f = fakePlayer(snap({ state: 'playing', positionUs: 0 }));
    const m = mount(f.player, true);
    await flush();
    f.emit('progress', { ...progress(1_000_000), nativeTimestampMs: 9_950 });
    await flush();
    f.getStatus.mockClear();
    m.onChange.mockClear();
    jest.setSystemTime(10_100);
    runFrame();
    expect(m.read().positionUs).toBe(1_150_000);
    expect(m.onChange).toHaveBeenCalled();
    jest.setSystemTime(10_200);
    runFrame();
    expect(m.read().positionUs).toBe(1_250_000);
    // Frames do not read the native status.
    expect(f.getStatus).not.toHaveBeenCalled();
  });

  it('holds the reported position while paused and stops ticking', async () => {
    const f = fakePlayer(snap({ state: 'playing', positionUs: 0 }));
    const m = mount(f.player, true);
    await flush();
    f.emit('stateChanged', {
      state: 'paused',
      previousState: 'playing',
      positionUs: 2_000_000,
    });
    await flush();
    jest.setSystemTime(10_500);
    runFrame();
    expect(m.read().positionUs).toBe(2_000_000);
    expect(frames.length).toBe(0);
  });

  it('a stats refresh does not move the base time of the position', async () => {
    const f = fakePlayer(snap({ state: 'playing', positionUs: 0 }));
    const m = mount(f.player, true);
    await flush();
    f.emit('progress', { ...progress(1_000_000), nativeTimestampMs: 10_000 });
    jest.setSystemTime(10_300);
    f.setNative(snap({ state: 'playing', stats: stats(42) }));
    f.emit('firstFrameRendered', { positionUs: 1_000_000 });
    await flush();
    runFrame();
    expect(m.read().stats.framesRendered).toBe(42);
    // firstFrameRendered reports 1_000_000 at 10_300: 1_000_000 + 0.
    expect(m.read().positionUs).toBe(1_000_000);
    jest.setSystemTime(10_400);
    runFrame();
    expect(m.read().positionUs).toBe(1_100_000);
  });

  it('glides near the edge of a growing live buffer instead of stepping', async () => {
    // A preview 50 ms behind a recording buffer that grows in real time:
    // progress every 250 ms reports the position and the edge. Between the
    // events the edge moves on, and the position with it.
    const recording = {
      state: 'playing' as const,
      bufferKind: 'liveVideoBuffer' as const,
      durationUs: null,
      positionUs: 0,
      liveEdgeUs: 50_000,
      seekableRange: { startUs: 0, endUs: 50_000 },
    };
    const f = fakePlayer(snap(recording));
    const m = mount(f.player, true);
    await flush();
    const liveProgress = (positionUs: number, at: number) => ({
      positionUs,
      seekableRange: { startUs: 0, endUs: positionUs + 50_000 },
      liveEdgeUs: positionUs + 50_000,
      nativeTimestampMs: at,
    });
    f.emit('progress', liveProgress(1_000_000, 10_000));
    f.emit('progress', liveProgress(1_250_000, 10_250));
    await flush();
    const seen: number[] = [];
    for (const t of [10_270, 10_300, 10_400, 10_490]) {
      jest.setSystemTime(t);
      runFrame();
      seen.push(m.read().positionUs);
    }
    // 1_250_000 + the time since; the old clamp to the reported edge stopped at 1_300_000.
    expect(seen).toEqual([1_270_000, 1_300_000, 1_400_000, 1_490_000]);
  });

  it('stops ticking after unsubscribe', async () => {
    const f = fakePlayer(snap({ state: 'playing', positionUs: 0 }));
    const m = mount(f.player, true);
    await flush();
    runFrame();
    m.unsub();
    runFrame();
    expect(frames.length).toBe(0);
  });

  it('without smoothPosition the position only moves with events', async () => {
    const f = fakePlayer(snap({ state: 'playing', positionUs: 0 }));
    const m = mount(f.player);
    await flush();
    f.emit('progress', { ...progress(1_000_000), nativeTimestampMs: 9_950 });
    jest.setSystemTime(10_300);
    runFrame();
    expect(m.read().positionUs).toBe(1_000_000);
    expect(frames.length).toBe(0);
  });
});
