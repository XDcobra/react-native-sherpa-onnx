const listeners: Record<string, Array<(e: unknown) => void>> = {};

jest.mock('react-native', () => {
  const mockNative = {
    startFileIngestToLiveBuffer: jest.fn(),
    cancelDecode: jest.fn(),
  };
  return {
    NativeEventEmitter: class {
      addListener(name: string, cb: (e: unknown) => void) {
        (listeners[name] ??= []).push(cb);
        return {
          remove: () => {
            listeners[name] = (listeners[name] ?? []).filter((l) => l !== cb);
          },
        };
      }
    },
    NativeModules: { SherpaOnnx: {} },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    __mockNative: mockNative,
  };
});

import { ingestFileToLiveAudioBuffer } from '../index';

const emit = (name: string, e: unknown) =>
  (listeners[name] ?? []).slice().forEach((l) => l(e));

describe('ingestFileToLiveAudioBuffer cancel settles on the native event', () => {
  const liveBufferId = 'live_11111111-1111-1111-1111-111111111111';
  const source = { type: 'fs', path: '/tmp/a.wav' } as any;
  const mockNative = (
    jest.requireMock('react-native') as {
      __mockNative: {
        startFileIngestToLiveBuffer: jest.Mock;
        cancelDecode: jest.Mock;
      };
    }
  ).__mockNative;

  const opIdOf = () => mockNative.startFileIngestToLiveBuffer.mock.calls[0][7];

  beforeEach(() => {
    jest.useFakeTimers();
    for (const k of Object.keys(listeners)) delete listeners[k];
    mockNative.startFileIngestToLiveBuffer.mockReset();
    mockNative.cancelDecode.mockReset();
    mockNative.startFileIngestToLiveBuffer.mockResolvedValue({
      ingestId: 'i1',
    });
  });
  afterEach(() => jest.useRealTimers());

  it('cancel() keeps done pending until decodeComplete, then rejects DECODE_CANCELLED', async () => {
    const handle = await ingestFileToLiveAudioBuffer(
      liveBufferId as any,
      source
    );
    let settled = false;
    const result = handle.done.then(
      () => (settled = true),
      (e) => {
        settled = true;
        return e;
      }
    );
    handle.cancel();
    expect(mockNative.cancelDecode).toHaveBeenCalledWith(opIdOf());
    await Promise.resolve();
    expect(settled).toBe(false);
    emit('decodeComplete', {
      operationId: opIdOf(),
      success: false,
      errorCode: 'DECODE_CANCELLED',
    });
    await expect(result).resolves.toMatchObject({
      code: 'DECODE_CANCELLED',
      name: 'AbortError',
    });
  });

  it('an abort signal behaves the same', async () => {
    const ac = new AbortController();
    const handle = await ingestFileToLiveAudioBuffer(
      liveBufferId as any,
      source,
      {
        signal: ac.signal,
      }
    );
    let settled = false;
    const result = handle.done.catch((e) => {
      settled = true;
      return e;
    });
    ac.abort();
    await Promise.resolve();
    expect(settled).toBe(false);
    emit('decodeComplete', { operationId: opIdOf(), success: true });
    await expect(result).resolves.toMatchObject({
      code: 'DECODE_CANCELLED',
      name: 'AbortError',
    });
  });

  it('rejects after a bounded wait when no event arrives', async () => {
    const handle = await ingestFileToLiveAudioBuffer(
      liveBufferId as any,
      source
    );
    const result = handle.done.catch((e) => e);
    handle.cancel();
    jest.advanceTimersByTime(4000);
    await Promise.resolve();
    jest.advanceTimersByTime(1500);
    await expect(result).resolves.toMatchObject({
      code: 'DECODE_CANCELLED',
      name: 'AbortError',
    });
    expect((listeners.decodeComplete ?? []).length).toBe(0);
  });

  it('cancel twice asks native once; without cancel the event resolves', async () => {
    const handle = await ingestFileToLiveAudioBuffer(
      liveBufferId as any,
      source
    );
    handle.cancel();
    handle.cancel();
    expect(mockNative.cancelDecode).toHaveBeenCalledTimes(1);
    handle.done.catch(() => {});
    jest.advanceTimersByTime(6000);

    mockNative.startFileIngestToLiveBuffer.mockClear();
    const second = await ingestFileToLiveAudioBuffer(
      liveBufferId as any,
      source
    );
    emit('decodeComplete', {
      operationId: opIdOf(),
      success: true,
      totalFramesIngested: 5,
    });
    await expect(second.done).resolves.toMatchObject({
      totalFramesIngested: 5,
    });
  });

  it('an abort during the native start is not lost: cancelDecode is called once the start resolved', async () => {
    const ac = new AbortController();
    let resolveStart: (v: { ingestId: string }) => void = () => {};
    mockNative.startFileIngestToLiveBuffer.mockReturnValue(
      new Promise((resolve) => {
        resolveStart = resolve;
      })
    );
    const pending = ingestFileToLiveAudioBuffer(liveBufferId as any, source, {
      signal: ac.signal,
    });
    ac.abort();
    // An early cancel would be dropped by the native operation lease: nothing is sent yet.
    expect(mockNative.cancelDecode).not.toHaveBeenCalled();
    resolveStart({ ingestId: 'i1' });
    const handle = await pending;
    expect(mockNative.cancelDecode).toHaveBeenCalledTimes(1);
    expect(mockNative.cancelDecode).toHaveBeenCalledWith(opIdOf());
    const result = handle.done.catch((e) => e);
    emit('decodeComplete', { operationId: opIdOf(), success: true });
    await expect(result).resolves.toMatchObject({
      code: 'DECODE_CANCELLED',
      name: 'AbortError',
    });
  });

  it('an abort during the start that never gets a native event still settles done after the bounded wait', async () => {
    const ac = new AbortController();
    let resolveStart: (v: { ingestId: string }) => void = () => {};
    mockNative.startFileIngestToLiveBuffer.mockReturnValue(
      new Promise((resolve) => {
        resolveStart = resolve;
      })
    );
    const pending = ingestFileToLiveAudioBuffer(liveBufferId as any, source, {
      signal: ac.signal,
    });
    ac.abort();
    resolveStart({ ingestId: 'i1' });
    const handle = await pending;
    const result = handle.done.catch((e) => e);
    jest.advanceTimersByTime(6000);
    await expect(result).resolves.toMatchObject({ code: 'DECODE_CANCELLED' });
  });
});
