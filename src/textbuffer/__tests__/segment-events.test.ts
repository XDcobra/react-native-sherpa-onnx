jest.mock('react-native', () => {
  const mockNative = {
    createLiveTextBuffer: jest.fn(),
    appendLiveTextSegment: jest.fn(),
    getLiveTextBufferSegments: jest.fn(),
    getLiveTextBufferPartialSlice: jest.fn(),
    setLiveTextBufferPartial: jest.fn(),
    finalizeLiveTextBuffer: jest.fn(),
    releasePipelineTextBuffer: jest.fn(),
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
          const current = listeners.get(eventName);
          current?.delete(cb);
        },
      };
    }
  }

  const emitEvent = (eventName: string, payload: unknown): void => {
    const set = listeners.get(eventName);
    if (!set) return;
    for (const cb of set) {
      cb(payload);
    }
  };

  const resetEvents = (): void => {
    listeners.clear();
  };

  return {
    NativeEventEmitter: MockNativeEventEmitter,
    TurboModuleRegistry: {
      getEnforcing: () => mockNative,
    },
    NativeModules: {
      SherpaOnnx: mockNative,
    },
    __mockNative: mockNative,
    __emitEvent: emitEvent,
    __resetEvents: resetEvents,
  };
});

import {
  appendLiveTextSegment,
  createEmptyLiveTextBuffer,
  finalizeLiveTextBuffer,
  getLiveTextBufferSegments,
  readLiveTextPartial,
  readLiveTextSegment,
  subscribeLiveTextBufferEvents,
  releasePipelineTextBuffer,
} from '../index';
import { liveTextNotifyToTextSegment } from '../liveTextSegment';

describe('textbuffer segment event wiring', () => {
  const liveBufferId = 'txt_live_11111111-1111-1111-1111-111111111111';
  const reactNativeMock = jest.requireMock('react-native') as any;
  const mockNative = reactNativeMock.__mockNative;
  const emitEvent = reactNativeMock.__emitEvent as (
    eventName: string,
    payload: unknown
  ) => void;

  beforeEach(() => {
    jest.clearAllMocks();
    mockNative.createLiveTextBuffer.mockResolvedValue({
      bufferId: liveBufferId,
      state: 'recording',
      totalCharsWritten: 0,
      revision: 0,
      segmentCount: 0,
      spoolMode: 'on',
      spoolEnabled: true,
      spoolReady: false,
      spoolBytes: 0,
    });
    mockNative.appendLiveTextSegment.mockResolvedValue({ segmentIndex: 0 });
    mockNative.getLiveTextBufferSegments.mockResolvedValue({
      segments: [
        {
          text: 'hello',
          source: 'append',
          segmentIndex: 0,
          meta: {
            __segmentReason: 'manual_commit',
            __segmentSource: 'manual',
            __segmentCreatedAtMs: 123,
          },
        },
      ],
    });
    mockNative.getLiveTextBufferPartialSlice.mockResolvedValue('');
    mockNative.setLiveTextBufferPartial.mockResolvedValue(null);
    mockNative.finalizeLiveTextBuffer.mockResolvedValue(null);
    mockNative.releasePipelineTextBuffer.mockResolvedValue(null);
  });

  it('delivers worker and manual segments in native commit order', async () => {
    const onSegment = jest.fn();
    const ref = await createEmptyLiveTextBuffer({ onSegment });
    mockNative.appendLiveTextSegment.mockResolvedValueOnce({ segmentIndex: 1 });

    await expect(appendLiveTextSegment(ref.bufferId, 'hello')).resolves.toEqual(
      {
        segmentIndex: 1,
      }
    );
    expect(onSegment).not.toHaveBeenCalled();

    emitEvent('pipelineLiveTextSegmentAppended', {
      liveBufferId,
      totalSegments: 1,
      segmentIndex: 0,
      utf16Length: 7,
      source: 'stt_stream',
    });
    emitEvent('pipelineLiveTextSegmentAppended', {
      liveBufferId,
      totalSegments: 2,
      segmentIndex: 1,
      utf16Length: 5,
      source: 'append',
    });

    expect(onSegment.mock.calls.map(([event]) => event.segmentIndex)).toEqual([
      0, 1,
    ]);
    await releasePipelineTextBuffer(ref.bufferId);
  });

  it.each([true, false])(
    'drops stale events with __DEV__ = %s',
    async (dev) => {
      const ref = await createEmptyLiveTextBuffer();
      const onSegment = jest.fn();
      const unsubscribe = subscribeLiveTextBufferEvents(ref.bufferId, {
        onSegment,
      });
      const flag = jest.replaceProperty(
        globalThis as typeof globalThis & { __DEV__: boolean },
        '__DEV__',
        dev
      );
      const warn = jest.spyOn(console, 'warn').mockImplementation(() => {});
      try {
        const emit = (segmentIndex: number) =>
          emitEvent('pipelineLiveTextSegmentAppended', {
            liveBufferId,
            segmentIndex,
          });
        emit(2);
        emit(1);
        emit(3);
        expect(
          onSegment.mock.calls.map(([event]) => event.segmentIndex)
        ).toEqual([2, 3]);
        expect(warn).toHaveBeenCalledTimes(dev ? 1 : 0);
      } finally {
        warn.mockRestore();
        flag.restore();
        unsubscribe();
        await releasePipelineTextBuffer(ref.bufferId);
      }
    }
  );

  it('auto-commits remaining partial on finalize when segmentation is active', async () => {
    const ref = await createEmptyLiveTextBuffer();

    mockNative.getLiveTextBufferPartialSlice.mockResolvedValue('tail partial');
    mockNative.appendLiveTextSegment.mockResolvedValue({ segmentIndex: 1 });

    await finalizeLiveTextBuffer(ref.bufferId);

    expect(mockNative.appendLiveTextSegment).toHaveBeenCalledWith(
      liveBufferId,
      'tail partial',
      undefined,
      undefined,
      expect.objectContaining({
        __segmentReason: 'finalize',
        __segmentSource: 'manual',
      })
    );
    expect(mockNative.setLiveTextBufferPartial).toHaveBeenCalledWith(
      liveBufferId,
      ''
    );
    expect(mockNative.finalizeLiveTextBuffer).toHaveBeenCalledWith(
      liveBufferId
    );
  });

  it('dispatches onSegment notify from native worker segment events', async () => {
    const onSegment = jest.fn();
    const ref = await createEmptyLiveTextBuffer({ onSegment });

    emitEvent('pipelineLiveTextSegmentAppended', {
      liveBufferId,
      source: 'stt_stream',
      segmentIndex: 2,
      totalSegments: 3,
      utf16Length: 13,
    });

    expect(onSegment).toHaveBeenCalledTimes(1);
    expect(onSegment.mock.calls[0][0]).toMatchObject({
      liveBufferId,
      totalSegments: 3,
      segmentIndex: 2,
      utf16Length: 13,
      source: 'stt_stream',
    });

    ref.unsubscribeEvents();
  });

  it('dispatches onPartial notify without partialText payload', async () => {
    const onPartial = jest.fn();
    const ref = await createEmptyLiveTextBuffer({ onPartial });

    emitEvent('pipelineLiveTextPartial', {
      liveBufferId,
      source: 'stt_stream',
      revision: 4,
      utf16Length: 11,
    });

    expect(onPartial).toHaveBeenCalledTimes(1);
    expect(onPartial.mock.calls[0][0]).toEqual({
      liveBufferId,
      source: 'stt_stream',
      revision: 4,
      utf16Length: 11,
    });

    ref.unsubscribeEvents();
  });

  it('readLiveTextPartial and readLiveTextSegment pull via slice APIs', async () => {
    mockNative.getLiveTextBufferPartialSlice.mockResolvedValue('partial hi');
    mockNative.getLiveTextBufferSegments.mockResolvedValue({
      segments: [
        {
          text: 'committed',
          source: 'stt_stream',
          segmentIndex: 1,
        },
      ],
    });

    const partial = await readLiveTextPartial({
      liveBufferId,
      source: 'stt_stream',
      revision: 1,
      utf16Length: 10,
    });
    expect(partial).toBe('partial hi');
    expect(mockNative.getLiveTextBufferPartialSlice).toHaveBeenCalledWith(
      liveBufferId,
      0,
      10
    );

    const segment = await readLiveTextSegment({
      liveBufferId,
      segmentIndex: 1,
      totalSegments: 2,
      utf16Length: 9,
      source: 'stt_stream',
    });
    expect(segment).toMatchObject({
      text: 'committed',
      segmentIndex: 1,
      source: 'stt_stream',
    });
    expect(mockNative.getLiveTextBufferSegments).toHaveBeenCalledWith(
      liveBufferId,
      1,
      1,
      {} // never undefined: iOS would get a null reference
    );
  });

  it('getLiveTextBufferSegments passes startTimeUs through and omits it when absent', async () => {
    mockNative.getLiveTextBufferSegments.mockResolvedValue({
      segments: [
        {
          text: 'second line',
          source: 'stt_stream',
          segmentIndex: 1,
          timestampsUs: [0, 400000],
          startTimeUs: 12340000,
        },
        {
          text: 'manual',
          source: 'append',
          segmentIndex: 2,
          timestampsUs: [],
        },
        {
          text: 'bad',
          source: 'stt_stream',
          segmentIndex: 3,
          startTimeUs: Number.NaN,
        },
      ],
    });

    const segments = await getLiveTextBufferSegments(liveBufferId, 1, 3, {
      includeTimestamps: true,
    });

    expect(segments[0]).toMatchObject({
      timestampsUs: [0, 400000],
      startTimeUs: 12340000,
    });
    expect(segments[1]).not.toHaveProperty('startTimeUs');
    expect(segments[2]).not.toHaveProperty('startTimeUs');
  });

  it('liveTextNotifyToTextSegment carries startTimeUs into the domain segment', () => {
    const event = {
      liveBufferId,
      segmentIndex: 1,
      totalSegments: 2,
      utf16Length: 11,
      source: 'stt_stream' as const,
    };
    const withStart = liveTextNotifyToTextSegment(event, {
      text: 'second line',
      source: 'stt_stream',
      segmentIndex: 1,
      startTimeUs: 5000000,
    });
    expect(withStart.startTimeUs).toBe(5000000);
    const without = liveTextNotifyToTextSegment(event, {
      text: 'second line',
      source: 'stt_stream',
      segmentIndex: 1,
    });
    expect(without).not.toHaveProperty('startTimeUs');
  });

  it('subscribeLiveTextBufferEvents works after creation without initial callbacks', async () => {
    const uniqueBufferId = 'txt_live_22222222-2222-2222-2222-222222222222';
    mockNative.createLiveTextBuffer.mockResolvedValueOnce({
      bufferId: uniqueBufferId,
      state: 'recording',
    });
    const onSegment = jest.fn();
    const ref = await createEmptyLiveTextBuffer(); // No initial callbacks

    const unsubscribe = subscribeLiveTextBufferEvents(ref.bufferId, {
      onSegment,
    });

    emitEvent('pipelineLiveTextSegmentAppended', {
      liveBufferId: uniqueBufferId,
      source: 'append',
      segmentIndex: 1,
      totalSegments: 1,
      utf16Length: 18,
    });

    expect(onSegment).toHaveBeenCalledTimes(1);

    unsubscribe();

    emitEvent('pipelineLiveTextSegmentAppended', {
      liveBufferId: uniqueBufferId,
      source: 'append',
      segmentIndex: 2,
      totalSegments: 2,
      utf16Length: 24,
    });

    expect(onSegment).toHaveBeenCalledTimes(1); // Still 1
  });

  it('supports multiple subscriptions and targeted unsubscriptions', async () => {
    const uniqueBufferId = 'txt_live_33333333-3333-3333-3333-333333333333';
    mockNative.createLiveTextBuffer.mockResolvedValueOnce({
      bufferId: uniqueBufferId,
      state: 'recording',
    });
    const cb1 = jest.fn();
    const cb2 = jest.fn();

    const ref = await createEmptyLiveTextBuffer();

    const unsub1 = subscribeLiveTextBufferEvents(ref.bufferId, {
      onSegment: cb1,
    });
    const unsub2 = subscribeLiveTextBufferEvents(ref.bufferId, {
      onSegment: cb2,
    });

    emitEvent('pipelineLiveTextSegmentAppended', {
      liveBufferId: uniqueBufferId,
      source: 'append',
      segmentIndex: 1,
      totalSegments: 1,
      utf16Length: 7,
    });

    expect(cb1).toHaveBeenCalledTimes(1);
    expect(cb2).toHaveBeenCalledTimes(1);

    unsub1(); // Only cb1 should stop

    emitEvent('pipelineLiveTextSegmentAppended', {
      liveBufferId: uniqueBufferId,
      source: 'append',
      segmentIndex: 2,
      totalSegments: 2,
      utf16Length: 7,
    });

    expect(cb1).toHaveBeenCalledTimes(1);
    expect(cb2).toHaveBeenCalledTimes(2);

    unsub2();
  });

  it('combines create callbacks and subscribe callbacks cleanly', async () => {
    const uniqueBufferId = 'txt_live_44444444-4444-4444-4444-444444444444';
    mockNative.createLiveTextBuffer.mockResolvedValueOnce({
      bufferId: uniqueBufferId,
      state: 'recording',
    });
    const createCb = jest.fn();
    const subCb = jest.fn();

    const ref = await createEmptyLiveTextBuffer({ onSegment: createCb });
    const unsub = subscribeLiveTextBufferEvents(ref.bufferId, {
      onSegment: subCb,
    });

    emitEvent('pipelineLiveTextSegmentAppended', {
      liveBufferId: uniqueBufferId,
      source: 'append',
      segmentIndex: 1,
      totalSegments: 1,
      utf16Length: 7,
    });

    expect(createCb).toHaveBeenCalledTimes(1);
    expect(subCb).toHaveBeenCalledTimes(1);

    ref.unsubscribeEvents(); // Only removes createCb

    emitEvent('pipelineLiveTextSegmentAppended', {
      liveBufferId: uniqueBufferId,
      source: 'append',
      segmentIndex: 2,
      totalSegments: 2,
      utf16Length: 7,
    });

    expect(createCb).toHaveBeenCalledTimes(1);
    expect(subCb).toHaveBeenCalledTimes(2);

    unsub();
  });

  it('has no error callback: a stray error event reaches nobody', async () => {
    const onPartial = jest.fn();
    const onSegment = jest.fn();
    const ref = await createEmptyLiveTextBuffer({
      onPartial,
      onSegment,
      // A caller that still passes the removed callback is ignored, never subscribed.
      onError: jest.fn(),
    } as any);
    const strayError = jest.fn();
    const unsub = subscribeLiveTextBufferEvents(ref.bufferId, {
      onError: strayError,
    } as any);
    emitEvent('pipelineLiveTextError', {
      liveBufferId: ref.bufferId,
      message: 'boom',
    });
    expect(strayError).not.toHaveBeenCalled();
    expect(onPartial).not.toHaveBeenCalled();
    expect(onSegment).not.toHaveBeenCalled();
    unsub();
    ref.unsubscribeEvents();
  });
});
