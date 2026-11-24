# Memory-pressure event

`react-native-sherpa-onnx/memory` reports the OS memory signals to JavaScript after the SDK has reacted to them.

```ts
import { onMemoryPressure } from 'react-native-sherpa-onnx/memory';

const sub = onMemoryPressure((event) => {
  if (event.level === 'critical') releaseMyOwnCaches();
});
// later: sub.remove();
```

The module listens from the moment the SDK is loaded. It needs no video buffer.

## What the OS signals

| Platform | Signal | `source` | `platformLevel` | `level` |
| --- | --- | --- | --- | --- |
| Android | `ComponentCallbacks2.onTrimMemory` | `trimMemory` | the int: 5 `RUNNING_MODERATE`, 10 `RUNNING_LOW`, 15 `RUNNING_CRITICAL`, 20 `UI_HIDDEN`, 40 `BACKGROUND`, 60 `MODERATE`, 80 `COMPLETE` | `critical` from 80, else `moderate` |
| Android | `onLowMemory` | `lowMemory` | 80 | `critical` |
| iOS | `UIApplicationDidReceiveMemoryWarningNotification` | `memoryWarning` | `'warning'` | `critical` |
| iOS | `DISPATCH_SOURCE_TYPE_MEMORYPRESSURE` warn | `dispatchSource` | `'warn'` | `moderate` |
| iOS | `DISPATCH_SOURCE_TYPE_MEMORYPRESSURE` critical | `dispatchSource` | `'critical'` | `critical` |

`platformLevelName` gives the name of the level (`RUNNING_LOW`, `MEMORY_WARNING`, `DISPATCH_WARN`, ...). `UI_HIDDEN` is not a memory shortage; it arrives as a `moderate` event and is dropped like the others, so filter on `platformLevel` if you do not want it.

## What the SDK drops

The SDK drops before the event is delivered. Only the video buffers hold memory that can be given back:

| Level | Dropped |
| --- | --- |
| `moderate` | The decoded frames of every video buffer that no lease holds. Frames in use stay. |
| `critical` | The above, the sticky decode session of every buffer (it is rebuilt on the next frame request), and the idle decoders of the decoder pool. A live video buffer that spools to disk trims its ring to the newest GOP. |

Nothing is dropped from audio buffers, image buffers, loaded models or the audio mixer: their memory is state the app asked for, and they are freed by releasing them.

## The event

```ts
type MemoryPressureEvent = {
  platform: 'android' | 'ios';
  source: 'trimMemory' | 'lowMemory' | 'memoryWarning' | 'dispatchSource';
  level: 'moderate' | 'critical';
  platformLevel: number | string;
  platformLevelName: string;
  timestampMs: number;
  /** Null when the video core never started. */
  native: {
    frameCacheBytesBefore: number;
    frameCacheBytesAfter: number;
    frameCacheBytesFreed: number;
    videoBuffers: number;
    decodeSessionsDropped: number;
    idleDecodersClosed: boolean;
    budgetUsedBytes: number;
    budgetLimitBytes: number;
  } | null;
  /** 'decodedFrames' | 'decodeSessions' | 'idleDecoders' */
  dropped: string[];
};
```

`native` counts the decoded frames of all video buffers before and after the drop, and the video memory budget afterwards. It is cheap: the numbers are read while the drop runs.

## Testing

- Android: `adb shell am send-trim-memory <package> RUNNING_CRITICAL` (or `COMPLETE`) sends a real `onTrimMemory`.
- iOS Simulator: Debug, Simulate Memory Warning.
- The example app shows the event on the Composition screen, with a button that decodes frames first so that there is something to drop.

## Notes

- A listener that throws does not stop the others.
- The Android payload travels as one JSON string and is parsed by `onMemoryPressure`; `parseMemoryPressureEvent` is exported for tests.
- The mapping from the Android trim level to the SDK's two levels is fixed: only `COMPLETE` and `onLowMemory` count as `critical`. `RUNNING_CRITICAL` (15) is `moderate`, so the sessions and idle decoders are kept while the app is in the foreground.
