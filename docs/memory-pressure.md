# Memory pressure (`react-native-sherpa-onnx/memory`)

## Introduction

`onMemoryPressure` reports the OS memory signals to JavaScript, after the SDK has dropped what it can give back for them. Use it to free your own caches, unused models or previews when the system runs low on memory.

**Import path:** `react-native-sherpa-onnx/memory`

The module listens from the moment the SDK is loaded and needs no video buffer. For model sizes and the OOM codes of the offline engines, see [memory-and-models.md](memory-and-models.md).

---

## Quick start

```ts
import { onMemoryPressure } from 'react-native-sherpa-onnx/memory';

const sub = onMemoryPressure((event) => {
  if (event.level === 'critical') releaseMyOwnCaches();
});
// later: sub.remove();
```

---

## API reference

### `onMemoryPressure(listener)`

```ts
function onMemoryPressure(listener: (event: MemoryPressureEvent) => void): { remove(): void };
```

```ts
const sub = onMemoryPressure((e) => console.log(e.level, e.platformLevelName, e.dropped));
```

Subscribes to the memory signals of the whole app, for example once in the app's root component. Each call adds its own listener; `remove()` takes only that one away. See [Subscribing](#subscribing) and [The event](#the-event).

### `parseMemoryPressureEvent(raw)`

```ts
function parseMemoryPressureEvent(raw: unknown): MemoryPressureEvent | null;
```

```ts
const event = parseMemoryPressureEvent(recordedPayload); // null if it is not a memory-pressure payload
```

Turns a raw native payload (a JSON string on Android, an object on iOS) into a `MemoryPressureEvent`, the same way `onMemoryPressure` does. Use it in tests of your own listener with recorded payloads.

---

## Subscribing

- **Push only.** The event arrives when the OS sends a signal, which may never happen. There is no getter for the current pressure, because neither Android nor iOS offers one. Keep the last event yourself if you need it.
- **No replay.** A signal that arrives before you subscribe is not delivered later. The SDK still drops its caches for it.
- **Any feature.** The event fires for the whole app, not only for video. Only the video buffers give memory back on their own (see [What the SDK drops](#what-the-sdk-drops)); everything else is yours to free, for example a loaded model that is not in use.
- **Listener errors are swallowed.** An exception thrown in your listener is caught so that the other listeners still run; it is not logged. Catch and report errors in your listener yourself.
- **Nothing to drop is still an event.** `dropped` is then empty, and `native` is `null` when the video core never started.

## What the OS signals

| Platform | Signal | `source` | `platformLevel` | `level` |
| --- | --- | --- | --- | --- |
| Android | `ComponentCallbacks2.onTrimMemory` | `trimMemory` | the int: 5 `RUNNING_MODERATE`, 10 `RUNNING_LOW`, 15 `RUNNING_CRITICAL`, 20 `UI_HIDDEN`, 40 `BACKGROUND`, 60 `MODERATE`, 80 `COMPLETE` | `critical` from 80 up to Android 13; from Android 14 (API 34) from 40 (`BACKGROUND`); else `moderate` |
| Android | `onLowMemory` | `lowMemory` | 80 | `critical` |
| iOS | `UIApplicationDidReceiveMemoryWarningNotification` | `memoryWarning` | `'warning'` | `critical` |
| iOS | `DISPATCH_SOURCE_TYPE_MEMORYPRESSURE` warn | `dispatchSource` | `'warn'` | `moderate` |
| iOS | `DISPATCH_SOURCE_TYPE_MEMORYPRESSURE` critical | `dispatchSource` | `'critical'` | `critical` |

`platformLevelName` gives the name of the level (`RUNNING_LOW`, `MEMORY_WARNING`, `DISPATCH_WARN`, …). `UI_HIDDEN` is not a memory shortage; it arrives as a `moderate` event and is dropped like the others, so filter on `platformLevel` if you do not want it.

**Why Android's `RUNNING_CRITICAL` (15) is `moderate`.** The app is in the foreground at the `RUNNING_*` levels. The decode sessions and decoders are what the next frame of a playing preview or a running export uses: closing them costs a decoder open and a seek, a visible stall, while the frame caches hold most of the memory that can go. They go at `COMPLETE` (80) and `onLowMemory`, when the app is in the background. Android 14 (API 34) and later send only `UI_HIDDEN` (20) and `BACKGROUND` (40) and do not call `onLowMemory`, so there `BACKGROUND` (the app went to the background) is `critical`; `UI_HIDDEN` is `moderate` on every version. An app that wants more at 15 can release its own video buffers or previews on `platformLevel >= 15`.

## What the SDK drops

The SDK drops before the event is delivered. Only the video buffers hold memory that can be given back:

| Level | Dropped |
| --- | --- |
| `moderate` | The decoded frames of every video buffer that are not in use. A live video buffer that spools to disk trims its ring to the newest GOP. |
| `critical` | The above, the open decode session of every buffer (it is opened again on the next frame request), and the idle decoders of the decoder pool. |

Nothing is dropped from audio buffers, image buffers, loaded models or the audio mixer: their memory is state the app asked for, and they are freed by releasing or destroying them.

## Simulating a signal

- Android: `adb shell am send-trim-memory <package> RUNNING_CRITICAL` (or `COMPLETE`) sends a real `onTrimMemory`.
- iOS Simulator: Debug › Simulate Memory Warning.

---

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onMemoryPressure(listener)` | `MemoryPressureEvent` | the OS sends a memory signal, after the SDK's own drop | no replay of earlier signals; listener exceptions are swallowed |

### The event

| Field | Meaning |
| --- | --- |
| `platform` | `'android'` \| `'ios'`. |
| `source` | `'trimMemory'` \| `'lowMemory'` \| `'memoryWarning'` \| `'dispatchSource'`, see [What the OS signals](#what-the-os-signals). |
| `level` | `'moderate'` \| `'critical'`. |
| `platformLevel` / `platformLevelName` | The platform's own level (Android int, iOS string) and its name. |
| `timestampMs` | Wall clock of the signal. |
| `dropped` | What the SDK freed: `'decodedFrames'` when frame-cache bytes were freed, `'decodeSessions'` when a session was closed, `'idleDecoders'` on every critical drop (the pool is told to close its idle decoders; how many it had is not counted). |
| `native` | Video memory around the drop, or `null` when the video core never started: `frameCacheBytesBefore` / `frameCacheBytesAfter` / `frameCacheBytesFreed` (decoded frames of all video buffers), `videoBuffers`, `decodeSessionsDropped`, `idleDecodersClosed`, `budgetUsedBytes` / `budgetLimitBytes` (the video memory budget after the drop). |

```ts
onMemoryPressure((e) => {
  if (e.platform === 'android' && Number(e.platformLevel) >= 15) closeIdlePreviews();
  if (e.native) console.log('freed', e.native.frameCacheBytesFreed, 'bytes of decoded frames');
});
```

## Types and constants

```ts
import { onMemoryPressure, parseMemoryPressureEvent } from 'react-native-sherpa-onnx/memory';

import type {
  MemoryPressureEvent, // the event payload
  MemoryPressureLevel, // 'moderate' | 'critical'
  MemoryPressureSource, // 'trimMemory' | 'lowMemory' | 'memoryWarning' | 'dispatchSource'
  MemoryPressureDropped, // 'decodedFrames' | 'decodeSessions' | 'idleDecoders'
  MemoryPressureNativeUsage, // the `native` readout
} from 'react-native-sherpa-onnx/memory';
```

## See also

- [memory-and-models.md](memory-and-models.md): model memory, OOM codes, release checklist.
- [videobuffer-offline.md](videobuffer-offline.md#budgets): the decoded-frame budget and the decoder slots.
- [videopreview.md](videopreview.md)

## Example app

The Composition screen of the example app shows the last event, with a button that decodes frames first so that there is something to drop.

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
