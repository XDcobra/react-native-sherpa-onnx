jest.mock('react-native', () => {
  const mockNative = {
    createLiveSegmentBuffer: jest.fn(),
    getLiveSegmentBufferSegments: jest.fn(),
    getLiveSegmentBufferSegmentCount: jest.fn(),
    releasePipelineSegmentBuffer: jest.fn(),
  };

  const listeners = new Map<string, Set<(payload: unknown) => void>>();

  class MockNativeEventEmitter {
    addListener(
      eventName: string,
      cb: (payload: unknown) => void
    ): { remove: () => void } {
      const set = listeners.get(eventName) ?? new Set();
      set.add(cb);
      listeners.set(eventName, set);
      return {
        remove: () => {
          listeners.get(eventName)?.delete(cb);
        },
      };
    }
  }

  return {
    NativeEventEmitter: MockNativeEventEmitter,
    TurboModuleRegistry: {
      getEnforcing: () => mockNative,
    },
    NativeModules: {
      SherpaOnnx: mockNative,
    },
    __mockNative: mockNative,
    __emitEvent: (eventName: string, payload: unknown): void => {
      const set = listeners.get(eventName);
      if (!set) return;
      for (const cb of set) cb(payload);
    },
  };
});

import {
  createEmptyLiveSegmentBuffer,
  readLiveSegment,
  subscribeLiveSegmentBufferEvents,
  releasePipelineSegmentBuffer,
} from '../index';

describe('segmentbuffer appended event wiring', () => {
  const liveBufferId = 'seg_live_11111111-1111-1111-1111-111111111111';
  const reactNativeMock = jest.requireMock('react-native') as any;
  const mockNative = reactNativeMock.__mockNative;
  const emitEvent = reactNativeMock.__emitEvent as (
    eventName: string,
    payload: unknown
  ) => void;

  beforeEach(() => {
    jest.clearAllMocks();
    mockNative.createLiveSegmentBuffer.mockResolvedValue({
      bufferId: liveBufferId,
      state: 'recording',
      segmentCount: 0,
      spoolMode: 'on',
      spoolEnabled: true,
      spoolReady: false,
      spoolBytes: 0,
    });
    mockNative.getLiveSegmentBufferSegments.mockResolvedValue({
      segments: [
        {
          id: 'seg_0',
          kind: 'speech',
          sourceAudioBufferId: 'live_audio_1',
          startSample: 0,
          endSample: 16000,
          sampleRate: 16000,
          durationUs: 1_000_000,
          payload: { source: 'vad' },
        },
      ],
    });
    mockNative.getLiveSegmentBufferSegmentCount.mockResolvedValue(1);
    mockNative.releasePipelineSegmentBuffer.mockResolvedValue(null);
  });

  it('dispatches notify-only onSegmentAppended without payload', async () => {
    const onSegmentAppended = jest.fn();
    const ref = await createEmptyLiveSegmentBuffer({ onSegmentAppended });

    emitEvent('pipelineLiveSegmentAppended', {
      segmentBufferId: liveBufferId,
      segmentId: 'seg_0',
      kind: 'speech',
      segmentIndex: 0,
      totalSegments: 1,
      sourceAudioBufferId: 'live_audio_1',
      startSample: 0,
      endSample: 16000,
      sampleRate: 16000,
      durationUs: 1_000_000,
      payload: { source: 'vad', shouldBeIgnored: true },
    });

    expect(onSegmentAppended).toHaveBeenCalledTimes(1);
    expect(onSegmentAppended.mock.calls[0][0]).toEqual({
      segmentBufferId: liveBufferId,
      segmentId: 'seg_0',
      kind: 'speech',
      segmentIndex: 0,
      totalSegments: 1,
      sourceAudioBufferId: 'live_audio_1',
      startSample: 0,
      endSample: 16000,
      sampleRate: 16000,
      durationUs: 1_000_000,
    });
    expect(onSegmentAppended.mock.calls[0][0].payload).toBeUndefined();

    ref.unsubscribeEvents();
  });

  it.each([true, false])(
    'dedupes repeated segmentIndex with __DEV__ = %s',
    async (dev) => {
      const onSegmentAppended = jest.fn();
      const ref = await createEmptyLiveSegmentBuffer({ onSegmentAppended });

      const payload = {
        segmentBufferId: liveBufferId,
        segmentId: 'seg_0',
        kind: 'speech',
        segmentIndex: 1,
        totalSegments: 2,
        sourceAudioBufferId: 'live_audio_1',
        startSample: 0,
        endSample: 100,
        sampleRate: 16000,
        durationUs: 10_000,
      };
      const flag = jest.replaceProperty(
        globalThis as typeof globalThis & { __DEV__: boolean },
        '__DEV__',
        dev
      );
      const warn = jest.spyOn(console, 'warn').mockImplementation(() => {});
      try {
        emitEvent('pipelineLiveSegmentAppended', payload);
        emitEvent('pipelineLiveSegmentAppended', payload);
        expect(onSegmentAppended).toHaveBeenCalledTimes(1);
        expect(warn).toHaveBeenCalledTimes(dev ? 1 : 0);
      } finally {
        warn.mockRestore();
        flag.restore();
        await releasePipelineSegmentBuffer(ref.bufferId);
      }
    }
  );

  it('readLiveSegment pulls via getLiveSegmentBufferSegments', async () => {
    const meta = await readLiveSegment({
      segmentBufferId: liveBufferId,
      segmentIndex: 0,
      totalSegments: 1,
      kind: 'speech',
      segmentId: 'seg_0',
      sourceAudioBufferId: 'live_audio_1',
      startSample: 0,
      endSample: 16000,
      sampleRate: 16000,
      durationUs: 1_000_000,
    });

    expect(mockNative.getLiveSegmentBufferSegments).toHaveBeenCalledWith(
      liveBufferId,
      0,
      1
    );
    expect(meta).toMatchObject({
      id: 'seg_0',
      kind: 'speech',
      payload: { source: 'vad' },
    });
  });

  it('subscribeLiveSegmentBufferEvents works after create', async () => {
    const onSegmentAppended = jest.fn();
    const ref = await createEmptyLiveSegmentBuffer();
    const unsub = subscribeLiveSegmentBufferEvents(ref.bufferId, {
      onSegmentAppended,
    });

    emitEvent('pipelineLiveSegmentAppended', {
      segmentBufferId: liveBufferId,
      segmentId: 'seg_1',
      kind: 'diarization',
      segmentIndex: 2,
      totalSegments: 3,
      sourceAudioBufferId: 'live_audio_1',
      startSample: 10,
      endSample: 20,
      sampleRate: 16000,
      durationUs: 1000,
    });

    expect(onSegmentAppended).toHaveBeenCalledTimes(1);
    expect(onSegmentAppended.mock.calls[0][0].kind).toBe('diarization');

    unsub();
    emitEvent('pipelineLiveSegmentAppended', {
      segmentBufferId: liveBufferId,
      segmentId: 'seg_2',
      kind: 'speech',
      segmentIndex: 3,
      totalSegments: 4,
      sourceAudioBufferId: 'live_audio_1',
      startSample: 20,
      endSample: 30,
      sampleRate: 16000,
      durationUs: 1000,
    });
    expect(onSegmentAppended).toHaveBeenCalledTimes(1);
  });

  it('has no error callback: a stray error event reaches nobody', () => {
    const onSegmentAppended = jest.fn();
    const strayError = jest.fn();
    const unsub = subscribeLiveSegmentBufferEvents(
      liveBufferId as any,
      {
        onSegmentAppended,
        // A caller that still passes the removed callback is ignored, never subscribed.
        onError: strayError,
      } as any
    );
    emitEvent('pipelineLiveSegmentError', {
      segmentBufferId: liveBufferId,
      message: 'boom',
    });
    expect(strayError).not.toHaveBeenCalled();
    expect(onSegmentAppended).not.toHaveBeenCalled();
    unsub();
  });
});
