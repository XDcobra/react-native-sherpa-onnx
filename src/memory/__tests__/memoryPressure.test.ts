const mockListeners: Array<(event: unknown) => void> = [];
const mockRemove = jest.fn();

jest.mock('react-native', () => ({
  NativeModules: { SherpaOnnx: {} },
  NativeEventEmitter: jest.fn().mockImplementation(() => ({
    addListener: (name: string, handler: (event: unknown) => void) => {
      if (name !== 'sherpaMemoryPressure') {
        throw new Error(`unexpected event ${name}`);
      }
      mockListeners.push(handler);
      return { remove: mockRemove };
    },
  })),
}));

import { onMemoryPressure, parseMemoryPressureEvent } from '../index';

const androidNative = {
  critical: false,
  frameCacheBytesBefore: 4_000_000,
  frameCacheBytesAfter: 0,
  videoBuffers: 2,
  decodeSessionsDropped: 0,
  idleDecodersClosed: false,
  budgetUsedBytes: 0,
  budgetLimitBytes: 64_000_000,
};

describe('parseMemoryPressureEvent', () => {
  it('reads the JSON string Android sends', () => {
    const event = parseMemoryPressureEvent(
      JSON.stringify({
        platform: 'android',
        source: 'trimMemory',
        platformLevel: 15,
        timestampMs: 1000,
        native: androidNative,
      })
    );
    expect(event).toMatchObject({
      platform: 'android',
      source: 'trimMemory',
      level: 'moderate',
      platformLevel: 15,
      platformLevelName: 'RUNNING_CRITICAL',
      timestampMs: 1000,
    });
    expect(event?.native?.frameCacheBytesFreed).toBe(4_000_000);
    expect(event?.dropped).toEqual(['decodedFrames']);
  });

  it('names every Android trim level', () => {
    const names: Record<number, string> = {
      5: 'RUNNING_MODERATE',
      10: 'RUNNING_LOW',
      15: 'RUNNING_CRITICAL',
      20: 'UI_HIDDEN',
      40: 'BACKGROUND',
      60: 'MODERATE',
      80: 'COMPLETE',
      33: 'LEVEL_33',
    };
    for (const [level, name] of Object.entries(names)) {
      const event = parseMemoryPressureEvent({
        platform: 'android',
        source: 'trimMemory',
        platformLevel: Number(level),
        timestampMs: 1,
      });
      expect(event?.platformLevelName).toBe(name);
    }
  });

  it('COMPLETE and onLowMemory are critical, even without native numbers', () => {
    const event = parseMemoryPressureEvent({
      platform: 'android',
      source: 'lowMemory',
      platformLevel: 80,
      timestampMs: 1,
    });
    expect(event?.level).toBe('critical');
    expect(event?.native).toBeNull();
    expect(event?.dropped).toEqual([]);
  });

  it('BACKGROUND is critical from Android 14 (API 34), moderate before', () => {
    const at = (sdkInt: number) =>
      parseMemoryPressureEvent({
        platform: 'android',
        source: 'trimMemory',
        platformLevel: 40,
        sdkInt,
        timestampMs: 1,
      })?.level;
    expect(at(34)).toBe('critical');
    expect(at(36)).toBe('critical');
    expect(at(33)).toBe('moderate');
    const hidden = parseMemoryPressureEvent({
      platform: 'android',
      source: 'trimMemory',
      platformLevel: 20,
      sdkInt: 36,
      timestampMs: 1,
    });
    expect(hidden?.level).toBe('moderate');
  });

  it('the native report decides the level when there is one', () => {
    const event = parseMemoryPressureEvent({
      platform: 'android',
      source: 'trimMemory',
      platformLevel: 40,
      sdkInt: 34,
      timestampMs: 1,
      native: { ...androidNative, critical: false },
    });
    expect(event?.level).toBe('moderate');
  });

  it('a critical native report lists the session and decoder drops', () => {
    const event = parseMemoryPressureEvent({
      platform: 'android',
      source: 'trimMemory',
      platformLevel: 80,
      timestampMs: 1,
      native: {
        ...androidNative,
        critical: true,
        decodeSessionsDropped: 1,
        idleDecodersClosed: true,
      },
    });
    expect(event?.level).toBe('critical');
    expect(event?.dropped).toEqual([
      'decodedFrames',
      'decodeSessions',
      'idleDecoders',
    ]);
  });

  it('maps the iOS signals', () => {
    const warning = parseMemoryPressureEvent({
      platform: 'ios',
      source: 'memoryWarning',
      platformLevel: 'warning',
      timestampMs: 5,
    });
    expect(warning).toMatchObject({
      level: 'critical',
      platformLevelName: 'MEMORY_WARNING',
    });
    const warn = parseMemoryPressureEvent({
      platform: 'ios',
      source: 'dispatchSource',
      platformLevel: 'warn',
      timestampMs: 5,
    });
    expect(warn).toMatchObject({
      level: 'moderate',
      platformLevelName: 'DISPATCH_WARN',
    });
    const critical = parseMemoryPressureEvent({
      platform: 'ios',
      source: 'dispatchSource',
      platformLevel: 'critical',
      timestampMs: 5,
    });
    expect(critical).toMatchObject({
      level: 'critical',
      platformLevelName: 'DISPATCH_CRITICAL',
    });
  });

  it('returns null for payloads it does not understand', () => {
    expect(parseMemoryPressureEvent('not json')).toBeNull();
    expect(parseMemoryPressureEvent(null)).toBeNull();
    expect(parseMemoryPressureEvent({ platform: 'web' })).toBeNull();
    expect(
      parseMemoryPressureEvent({ platform: 'ios', source: 'x', timestampMs: 1 })
    ).toBeNull();
  });

  it('freed bytes never go negative', () => {
    const event = parseMemoryPressureEvent({
      platform: 'android',
      source: 'trimMemory',
      platformLevel: 5,
      timestampMs: 1,
      native: {
        ...androidNative,
        frameCacheBytesBefore: 1,
        frameCacheBytesAfter: 9,
      },
    });
    expect(event?.native?.frameCacheBytesFreed).toBe(0);
    // Nothing freed: nothing listed as dropped (the docs: `dropped` is then empty).
    expect(event?.dropped).toEqual([]);
  });
});

describe('onMemoryPressure', () => {
  beforeEach(() => {
    mockListeners.length = 0;
    mockRemove.mockClear();
  });

  it('delivers parsed events and skips garbage', () => {
    const seen: unknown[] = [];
    const sub = onMemoryPressure((event) => seen.push(event));
    mockListeners[0]!('garbage');
    mockListeners[0]!({
      platform: 'ios',
      source: 'memoryWarning',
      platformLevel: 'warning',
      timestampMs: 9,
    });
    expect(seen).toHaveLength(1);
    expect(seen[0]).toMatchObject({ level: 'critical', timestampMs: 9 });
    sub.remove();
    expect(mockRemove).toHaveBeenCalledTimes(1);
  });

  it('a throwing listener does not break the stream', () => {
    const second = jest.fn();
    onMemoryPressure(() => {
      throw new Error('listener bug');
    });
    onMemoryPressure(second);
    const payload = {
      platform: 'ios',
      source: 'memoryWarning',
      platformLevel: 'warning',
      timestampMs: 9,
    };
    expect(() => mockListeners[0]!(payload)).not.toThrow();
    mockListeners[1]!(payload);
    expect(second).toHaveBeenCalledTimes(1);
  });
});
