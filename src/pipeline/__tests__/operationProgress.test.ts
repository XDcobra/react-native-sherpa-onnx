type Listener = (event: Record<string, unknown>) => void;

const mockListeners = new Map<string, Listener[]>();
const mockRemove = jest.fn();

jest.mock('react-native', () => ({
  NativeEventEmitter: jest.fn().mockImplementation(() => ({
    addListener: (eventName: string, handler: Listener) => {
      mockListeners.set(eventName, [
        ...(mockListeners.get(eventName) ?? []),
        handler,
      ]);
      return { remove: mockRemove };
    },
  })),
  NativeModules: { SherpaOnnx: {} },
}));

import {
  cancelNativeOperation,
  nextOperationId,
  sdkAbortError,
  withNativeOperation,
} from '../operationProgress';

const emit = (eventName: string, event: Record<string, unknown>) =>
  (mockListeners.get(eventName) ?? []).forEach((l) => l(event));

beforeEach(() => {
  mockListeners.clear();
  mockRemove.mockClear();
});

describe('nextOperationId', () => {
  it('is unique per call and keeps the prefix', () => {
    const a = nextOperationId('decode');
    const b = nextOperationId('decode');
    expect(a).not.toBe(b);
    expect(a.startsWith('decode_')).toBe(true);
  });

  it('carries a session token that differs after a module reload', () => {
    let first = '';
    let second = '';
    const now = jest.spyOn(Date, 'now');
    const random = jest.spyOn(Math, 'random');
    now.mockReturnValue(1_700_000_000_000);
    random.mockReturnValue(0.111111);
    jest.isolateModules(() => {
      first = require('../operationProgress').nextOperationId('x');
    });
    now.mockReturnValue(1_700_000_009_000);
    random.mockReturnValue(0.777777);
    jest.isolateModules(() => {
      second = require('../operationProgress').nextOperationId('x');
    });
    now.mockRestore();
    random.mockRestore();
    expect(first).not.toBe(second);
  });
});

describe('sdkAbortError', () => {
  it('is an AbortError carrying the code', () => {
    const err = sdkAbortError('DECODE_CANCELLED');
    expect(err.name).toBe('AbortError');
    expect(err.code).toBe('DECODE_CANCELLED');
    expect(err.message.startsWith('DECODE_CANCELLED:')).toBe(true);
  });
});

describe('cancelNativeOperation', () => {
  it('swallows a rejecting and a throwing cancel', async () => {
    expect(() =>
      cancelNativeOperation(() => Promise.reject(new Error('x')))
    ).not.toThrow();
    expect(() =>
      cancelNativeOperation(() => {
        throw new Error('y');
      })
    ).not.toThrow();
    await Promise.resolve();
  });
});

describe('reportProgress', () => {
  it('ignores a throwing callback and warns in development', () => {
    const warn = jest.spyOn(console, 'warn').mockImplementation(() => {});
    const { reportProgress } = require('../operationProgress');
    expect(() =>
      reportProgress(() => {
        throw new Error('boom');
      }, 1)
    ).not.toThrow();
    expect(warn).toHaveBeenCalledTimes(1);
    warn.mockRestore();
  });
});

describe('withNativeOperation', () => {
  const base = {
    prefix: 'op',
    cancelledCode: 'OP_CANCELLED',
    cancel: jest.fn(async () => undefined),
  };

  beforeEach(() => base.cancel.mockClear());

  it('resolves with the native result and passes the operation id', async () => {
    const run = jest.fn(async (id: string) => id);
    const id = await withNativeOperation({ ...base, run });
    expect(id).toBe(run.mock.calls[0]![0]);
    expect(id.startsWith('op_')).toBe(true);
  });

  it('feeds onProgress for its own operation only and removes the subscription', async () => {
    const onProgress = jest.fn();
    await withNativeOperation({
      ...base,
      eventName: 'opProgress',
      onProgress,
      run: async (operationId) => {
        emit('opProgress', { operationId: 'other', percent: 1 });
        emit('opProgress', { operationId, percent: 50 });
        return 'ok';
      },
    });
    expect(onProgress).toHaveBeenCalledTimes(1);
    expect(onProgress).toHaveBeenCalledWith(
      expect.objectContaining({ percent: 50 })
    );
    expect(mockRemove).toHaveBeenCalledTimes(1);
  });

  it('does not fail the operation when onProgress or mapEvent throws', async () => {
    const result = await withNativeOperation({
      ...base,
      eventName: 'opProgress',
      onProgress: () => {
        throw new Error('listener bug');
      },
      mapEvent: (raw, operationId) =>
        (raw as { operationId?: string }).operationId === operationId
          ? { p: 1 }
          : null,
      run: async (operationId) => {
        emit('opProgress', { operationId });
        return 'done';
      },
    });
    expect(result).toBe('done');
    const result2 = await withNativeOperation({
      ...base,
      eventName: 'opProgress',
      onProgress: jest.fn(),
      mapEvent: () => {
        throw new Error('mapper bug');
      },
      run: async (operationId) => {
        emit('opProgress', { operationId });
        return 'done2';
      },
    });
    expect(result2).toBe('done2');
  });

  it('rejects an already aborted signal with an AbortError before run', async () => {
    const controller = new AbortController();
    controller.abort();
    const run = jest.fn(async () => 'x');
    await expect(
      withNativeOperation({ ...base, signal: controller.signal, run })
    ).rejects.toMatchObject({ name: 'AbortError', code: 'OP_CANCELLED' });
    expect(run).not.toHaveBeenCalled();
    expect(base.cancel).not.toHaveBeenCalled();
  });

  it('cancels natively on abort and maps the native cancel rejection to an AbortError', async () => {
    const controller = new AbortController();
    await expect(
      withNativeOperation({
        ...base,
        signal: controller.signal,
        run: (operationId) =>
          new Promise((_, reject) => {
            base.cancel.mockImplementationOnce(async () => {
              reject(
                Object.assign(new Error('OP_CANCELLED: native'), {
                  code: 'OP_CANCELLED',
                })
              );
            });
            controller.abort();
            expect(operationId).toBeTruthy();
          }),
      })
    ).rejects.toMatchObject({ name: 'AbortError', code: 'OP_CANCELLED' });
    expect(base.cancel).toHaveBeenCalledTimes(1);
  });

  it('ignores a rejecting cancel (no unhandled rejection)', async () => {
    const controller = new AbortController();
    const cancel = jest.fn(() => Promise.reject(new Error('cancel failed')));
    const result = await withNativeOperation({
      ...base,
      cancel,
      signal: controller.signal,
      run: async () => {
        controller.abort();
        return 'finished';
      },
    });
    expect(result).toBe('finished');
    expect(cancel).toHaveBeenCalledTimes(1);
  });

  it('leaves other errors untouched and removes its abort listener', async () => {
    const controller = new AbortController();
    const remove = jest.spyOn(controller.signal, 'removeEventListener');
    const boom = Object.assign(new Error('OP_FAILED: x'), {
      code: 'OP_FAILED',
    });
    await expect(
      withNativeOperation({
        ...base,
        signal: controller.signal,
        run: async () => {
          throw boom;
        },
      })
    ).rejects.toBe(boom);
    expect(remove).toHaveBeenCalledWith('abort', expect.any(Function));
  });

  describe('abortedSignalWins', () => {
    const generic = () =>
      Object.assign(new Error('generic failure'), { code: 'OP_FAILED' });

    it('turns a generic native failure into the AbortError once the signal is aborted', async () => {
      const controller = new AbortController();
      const err = await withNativeOperation({
        ...base,
        signal: controller.signal,
        abortedSignalWins: true,
        run: async () => {
          controller.abort();
          throw generic();
        },
      }).catch((e: unknown) => e);
      expect(err).toMatchObject({ name: 'AbortError', code: 'OP_CANCELLED' });
    });

    it('keeps the native error when the signal is not aborted', async () => {
      const err = await withNativeOperation({
        ...base,
        signal: new AbortController().signal,
        abortedSignalWins: true,
        run: async () => {
          throw generic();
        },
      }).catch((e: unknown) => e);
      expect(err).toMatchObject({ code: 'OP_FAILED' });
    });

    it('keeps the native error without the flag even when the signal is aborted', async () => {
      const controller = new AbortController();
      const err = await withNativeOperation({
        ...base,
        signal: controller.signal,
        run: async () => {
          controller.abort();
          throw generic();
        },
      }).catch((e: unknown) => e);
      expect(err).toMatchObject({ code: 'OP_FAILED' });
    });
  });
});

describe('shapeNativeCancel', () => {
  const { shapeNativeCancel, sdkAbortError } = jest.requireActual(
    '../operationProgress'
  );

  it('turns a native cancelled rejection into an AbortError that keeps message and cause', () => {
    const native = Object.assign(new Error('TTS_CANCELLED: stopped'), {
      code: 'TTS_CANCELLED',
    });
    const shaped = shapeNativeCancel(native, 'TTS_CANCELLED');
    expect(shaped).toMatchObject({ name: 'AbortError', code: 'TTS_CANCELLED' });
    expect((shaped as Error).message).toContain('stopped');
    expect((shaped as { cause?: unknown }).cause).toBe(native);
  });

  it('returns an AbortError of the code as is', () => {
    const abort = sdkAbortError('TTS_CANCELLED');
    expect(shapeNativeCancel(abort, 'TTS_CANCELLED')).toBe(abort);
  });

  it('shapes another cancellation only when asked to', () => {
    const other = sdkAbortError('DECODE_CANCELLED');
    expect(shapeNativeCancel(other, 'TTS_CANCELLED')).toBe(other);
    expect(shapeNativeCancel(other, 'TTS_CANCELLED', () => true)).toMatchObject(
      { name: 'AbortError', code: 'TTS_CANCELLED' }
    );
  });

  it('leaves any other error alone', () => {
    const err = new Error('boom');
    expect(shapeNativeCancel(err, 'TTS_CANCELLED')).toBe(err);
  });
});
