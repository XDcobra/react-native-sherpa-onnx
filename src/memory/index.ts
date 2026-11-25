/**
 * Memory-pressure event (E14) — public API for react-native-sherpa-onnx/memory.
 *
 * The OS tells the app when memory runs low: Android `onTrimMemory` levels,
 * iOS `UIApplicationDidReceiveMemoryWarningNotification` and the
 * `DISPATCH_SOURCE_TYPE_MEMORYPRESSURE` levels. The SDK reacts first (it drops
 * the video buffers' unpinned decoded frames and, on a critical signal, the
 * decode sessions and idle decoders) and then reports the signal and what it
 * dropped, so the app can release its own caches too.
 */
import { NativeEventEmitter, NativeModules } from 'react-native';

/** The SDK's two levels. `critical` is the one that also drops decoders. */
export type MemoryPressureLevel = 'moderate' | 'critical';

export type MemoryPressureSource =
  | 'trimMemory'
  | 'lowMemory'
  | 'memoryWarning'
  | 'dispatchSource';

/** What the SDK freed. Only the video buffers hold droppable memory today. */
export type MemoryPressureNativeUsage = {
  /** Decoded frames of every video buffer, before and after the drop. Pinned frames stay. */
  frameCacheBytesBefore: number;
  frameCacheBytesAfter: number;
  /** `before - after`, never negative. */
  frameCacheBytesFreed: number;
  /** Number of video buffers the drop ran over. */
  videoBuffers: number;
  /** Buffers whose sticky decode session was released (critical only). */
  decodeSessionsDropped: number;
  /** The decoder pool closed its idle decoders (critical only). */
  idleDecodersClosed: boolean;
  /** The video memory budget after the drop, and its limit. */
  budgetUsedBytes: number;
  budgetLimitBytes: number;
};

/** What the SDK dropped for this signal. */
export type MemoryPressureDropped =
  | 'decodedFrames'
  | 'decodeSessions'
  | 'idleDecoders';

export type MemoryPressureEvent = {
  platform: 'android' | 'ios';
  source: MemoryPressureSource;
  /** The SDK's level (see {@link MemoryPressureLevel}). */
  level: MemoryPressureLevel;
  /** Android: the `onTrimMemory` int. iOS: `'warning'`, `'warn'` or `'critical'`. */
  platformLevel: number | string;
  /** Android: `RUNNING_LOW`, `UI_HIDDEN`, ...; iOS: `MEMORY_WARNING`, `DISPATCH_WARN`, `DISPATCH_CRITICAL`. */
  platformLevelName: string;
  /** Milliseconds since the epoch, when native code received the signal. */
  timestampMs: number;
  /** Null when the video core never started, so nothing was held. */
  native: MemoryPressureNativeUsage | null;
  dropped: MemoryPressureDropped[];
};

const ANDROID_TRIM_NAMES: Record<number, string> = {
  5: 'RUNNING_MODERATE',
  10: 'RUNNING_LOW',
  15: 'RUNNING_CRITICAL',
  20: 'UI_HIDDEN',
  40: 'BACKGROUND',
  60: 'MODERATE',
  80: 'COMPLETE',
};

const IOS_NAMES: Record<string, string> = {
  warning: 'MEMORY_WARNING',
  warn: 'DISPATCH_WARN',
  critical: 'DISPATCH_CRITICAL',
};

const SOURCES: readonly MemoryPressureSource[] = [
  'trimMemory',
  'lowMemory',
  'memoryWarning',
  'dispatchSource',
];

/**
 * The native mapping (`MapAndroidTrimLevel`): critical from COMPLETE (80) up
 * to Android 13; since API 34, which sends only UI_HIDDEN (20) and BACKGROUND
 * (40), from BACKGROUND. The native report's own flag decides when there is one.
 */
function androidTrimIsCritical(
  level: number,
  sdkInt: unknown,
  native: unknown
): boolean {
  if (native != null && typeof native === 'object') {
    const flag = (native as Record<string, unknown>).critical;
    if (typeof flag === 'boolean') return flag;
  }
  const api = typeof sdkInt === 'number' ? sdkInt : 0;
  return level >= (api >= 34 ? 40 : 80);
}

function num(value: unknown): number {
  return typeof value === 'number' && Number.isFinite(value) ? value : 0;
}

function parseNative(raw: unknown): MemoryPressureNativeUsage | null {
  if (raw == null || typeof raw !== 'object') return null;
  const r = raw as Record<string, unknown>;
  const before = num(r.frameCacheBytesBefore);
  const after = num(r.frameCacheBytesAfter);
  return {
    frameCacheBytesBefore: before,
    frameCacheBytesAfter: after,
    frameCacheBytesFreed: Math.max(0, before - after),
    videoBuffers: num(r.videoBuffers),
    decodeSessionsDropped: num(r.decodeSessionsDropped),
    idleDecodersClosed: r.idleDecodersClosed === true,
    budgetUsedBytes: num(r.budgetUsedBytes),
    budgetLimitBytes: num(r.budgetLimitBytes),
  };
}

/**
 * Reads one `sherpaMemoryPressure` payload (Android sends a JSON string, iOS an
 * object). Returns null for anything that is not a memory-pressure event.
 */
export function parseMemoryPressureEvent(
  raw: unknown
): MemoryPressureEvent | null {
  let value: unknown = raw;
  if (typeof raw === 'string') {
    try {
      value = JSON.parse(raw);
    } catch {
      return null;
    }
  }
  if (value == null || typeof value !== 'object') return null;
  const r = value as Record<string, unknown>;
  const platform = r.platform;
  if (platform !== 'android' && platform !== 'ios') return null;
  const source = SOURCES.find((s) => s === r.source);
  if (source == null) return null;
  const platformLevel = r.platformLevel;
  if (typeof platformLevel !== 'number' && typeof platformLevel !== 'string') {
    return null;
  }

  let name: string;
  let critical: boolean;
  if (platform === 'android') {
    const level = Number(platformLevel);
    name = ANDROID_TRIM_NAMES[level] ?? `LEVEL_${level}`;
    critical = androidTrimIsCritical(level, r.sdkInt, r.native);
  } else {
    name = IOS_NAMES[String(platformLevel)] ?? String(platformLevel);
    critical = platformLevel === 'warning' || platformLevel === 'critical';
  }

  const native = parseNative(r.native);
  const dropped: MemoryPressureDropped[] = [];
  if (native != null) {
    if (native.frameCacheBytesFreed > 0) dropped.push('decodedFrames');
    if (native.decodeSessionsDropped > 0) dropped.push('decodeSessions');
    if (native.idleDecodersClosed) dropped.push('idleDecoders');
  }

  return {
    platform,
    source,
    level: critical ? 'critical' : 'moderate',
    platformLevel,
    platformLevelName: name,
    timestampMs: num(r.timestampMs),
    native,
    dropped,
  };
}

/**
 * Listens for memory-pressure signals. The listener runs after the SDK has
 * dropped its own caches. Returns a subscription; call `remove()` to stop.
 */
export function onMemoryPressure(
  listener: (event: MemoryPressureEvent) => void
): {
  remove(): void;
} {
  const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
  const subscription = emitter.addListener(
    'sherpaMemoryPressure',
    (raw: unknown) => {
      const event = parseMemoryPressureEvent(raw);
      if (event == null) return;
      try {
        listener(event);
      } catch {
        // A listener bug must not stop the stream for other listeners.
      }
    }
  );
  return { remove: () => subscription.remove() };
}
