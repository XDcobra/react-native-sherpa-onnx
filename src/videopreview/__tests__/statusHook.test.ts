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

function stats(
  framesRendered = 0,
  framesDropped = 0,
  avOffsetMs = 0
): VideoPreviewSnapshot['stats'] {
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
): NonNullable<VideoPreviewSnapshot['stats']['renderer']> {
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
    videoSize: null,
    composition: null,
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

function mount(player: VideoPreviewPlayer) {
  harness.i = 0;
  // eslint-disable-next-line react-hooks/rules-of-hooks
  useVideoPreviewStatus(player);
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
    f.emit('firstFrameRendered', { positionMs: 0 });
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
