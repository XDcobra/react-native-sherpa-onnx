# Pipeline Audio Session Coordination

## Introduction

Global audio session and route coordination for mic capture + PCM playback.

Import from `react-native-sherpa-onnx/audio`.

Other exports from the same path: [save / encode / duration & container probe](./audio-conversion.md).

## Why this exists

Microphone capture and playback can run at the same time. Instead of configuring route/session per mic/player call, the SDK now uses a central coordinator per platform.

- iOS: coordinates a single process-wide `AVAudioSession`
- Android: coordinates AudioFocus + preferred devices across active `AudioRecord` / `AudioTrack`

This makes behavior deterministic when mic and playback overlap.

## Quick start

```ts
import {
  configurePipelineAudioSession,
  setPipelineAudioRoutePreference,
  getPipelineAudioSessionState,
  clearPipelineAudioRoutePreference,
  listAvailableInputDevices,
  listAvailableOutputDevices,
  subscribeAudioInputDevicesChanged,
} from 'react-native-sherpa-onnx/audio';

// Optional startup policy
await configurePipelineAudioSession({ keepActiveWhenIdle: false });

const [inputs, outputs] = await Promise.all([
  listAvailableInputDevices(),
  listAvailableOutputDevices(),
]);

const preferredInput = inputs.find((d) => d.canSelect && d.kind === 'built_in_mic');
const preferredOutput = outputs.find((d) => d.canSelect && d.kind === 'bluetooth');

// Optional global route preference
await setPipelineAudioRoutePreference({
  inputDeviceId: preferredInput?.id ?? null,
  outputDeviceId: preferredOutput?.id ?? null,
});

// Start mic / player normally (no per-call device ids)
// ...

const state = await getPipelineAudioSessionState();
console.log(state.profile, state.currentOutputDeviceId);

// Reset to system defaults
await clearPipelineAudioRoutePreference();
```

## API reference

### `configurePipelineAudioSession(config)`

```ts
function configurePipelineAudioSession(config: {
  keepActiveWhenIdle?: boolean;
}): Promise<void>;
```

- `keepActiveWhenIdle` (default `false`):
  - iOS: keep `AVAudioSession` active when no owners are active
  - Android: keep AudioFocus when no owners are active

### `setPipelineAudioRoutePreference(preference)`

```ts
function setPipelineAudioRoutePreference(preference: {
  inputDeviceId?: string | null;
  outputDeviceId?: string | null;
}): Promise<void>;
```

Applies globally to all active and future mic/player sessions.

Picking an input works before and during a recording. During a recording the capture continues in the same live buffer and `onMicInputChanged` reports the new input (see [mic pause, resume and input changes](./audiobuffer-streaming.md#mic-pause-resume-input-changes-and-input-loss)). Rejects with `AUDIO_SESSION_ROUTE_FAILED` when the device is not available. On Android a Bluetooth input also switches the communication device (or starts the voice link on older versions) while a mic capture is running.

### `listAvailableInputDevices()`

```ts
function listAvailableInputDevices(): Promise<
  Array<{
    id: string;
    name: string;
    kind: string;
    selected: boolean;
    default: boolean;
    canSelect: boolean;
  }>
>;
```

Lists selectable input devices for `inputDeviceId`:

```ts
const inputs = await listAvailableInputDevices();
await setPipelineAudioRoutePreference({ inputDeviceId: inputs[0].id });
```

Only inputs the SDK's capture can record from are listed, each with a name that tells it apart (`Built-in microphone (bottom)`, `Built-in microphone (back)`, the product name of a USB or Bluetooth input). Android's routing table also holds entries no app can record from, such as the voice-call receive path and the system's remote submix; they are left out, and `setPipelineAudioRoutePreference` rejects their ids with `AUDIO_SESSION_ROUTE_FAILED`. On iOS each port of `AVAudioSession.availableInputs` is one entry (the built-in microphone is one port; the system picks its front, back or bottom data source).

A preferred input that delivers no audio is dropped when the recording pauses with `input_lost`; see [mic pause, resume and input loss](./audiobuffer-streaming.md#mic-pause-resume-input-changes-and-input-loss).

### `listAvailableOutputDevices()`

```ts
function listAvailableOutputDevices(): Promise<
  Array<{
    id: string;
    name: string;
    kind: string;
    selected: boolean;
    default: boolean;
    canSelect: boolean;
  }>
>;
```

Lists selectable output devices for `outputDeviceId`.

### `subscribeAudioInputDevicesChanged(callback)`

```ts
function subscribeAudioInputDevicesChanged(
  callback: (devices: PipelineAudioDeviceInfo[]) => void
): () => void;
```

```ts
const off = subscribeAudioInputDevicesChanged(setInputs); // refresh a picker; off() to stop
```

Called with the fresh input list when an input device is added or removed (Bluetooth, wired headset, USB). Returns the unsubscribe function.

### `clearPipelineAudioRoutePreference()`

```ts
function clearPipelineAudioRoutePreference(): Promise<void>;
```

Clears global preference and returns routing to system defaults.

### `getPipelineAudioSessionState()`

```ts
function getPipelineAudioSessionState(): Promise<{
  active: boolean;
  profile: 'inactive' | 'playback' | 'duplex';
  activeMicOwners: number;
  activePcmOwners: number;
  preferredInputDeviceId: string | null;
  preferredOutputDeviceId: string | null;
  currentInputDeviceId: string | null;
  currentOutputDeviceId: string | null;
}>;
```

State fields:

- `profile`: computed profile from active owners
- `preferred*`: configured preference
- `current*`: effective routed device (may differ from preferred)

## Types and constants

```ts
import {
  configurePipelineAudioSession, // configure session-level coordinator policy
  setPipelineAudioRoutePreference, // set preferred input/output devices globally
  clearPipelineAudioRoutePreference, // clear preferred device overrides
  getPipelineAudioSessionState, // read current effective session snapshot
  listAvailableInputDevices, // enumerate microphone/input devices
  listAvailableOutputDevices, // enumerate playback/output devices
  subscribeAudioInputDevicesChanged, // get the fresh input list when a device appears or vanishes
} from 'react-native-sherpa-onnx/audio';

import type {
  PipelineAudioSessionConfig, // session config shape (keepActiveWhenIdle)
  PipelineAudioRoutePreference, // preferred input/output device ids
  PipelineAudioSessionState, // current profile/owner/device snapshot
  PipelineAudioDeviceInfo, // device descriptor returned by list APIs
} from 'react-native-sherpa-onnx/audio';
```

### Additional exported types

- `PipelineAudioProfile` — The coordinator's inactive, playback, or duplex profile.

## Error codes

- Import `AudioSessionErrorCode` as a type from `react-native-sherpa-onnx/audio` for the corresponding code strings.
- The same subpath exports `AudioSaveErrorCode`, `EncodeErrorCode`, and `ProbeErrorCode` for [audio conversion and probing](audio-conversion.md#error-codes).

| Code | Meaning |
| --- | --- |
| `AUDIO_SESSION_CONFIG_FAILED` | Session policy/configuration could not be applied |
| `AUDIO_SESSION_ROUTE_FAILED` | Route preference failed (device unavailable or not selectable) |
| `AUDIO_SESSION_STATE_FAILED` | Session state snapshot could not be read |

Other `AUDIO_*` errors may still surface from dependent mic/playback operations outside this coordinator API.

## Use case examples

<details>
<summary>Prefer Bluetooth output while keeping built-in mic as input</summary>

```ts
const [inputs, outputs] = await Promise.all([
  listAvailableInputDevices(),
  listAvailableOutputDevices(),
]);

const input = inputs.find((d) => d.kind === 'built_in_mic' && d.canSelect);
const output = outputs.find((d) => d.kind === 'bluetooth' && d.canSelect);

await setPipelineAudioRoutePreference({
  inputDeviceId: input?.id ?? null,
  outputDeviceId: output?.id ?? null,
});
```

</details>

<details>
<summary>Reset coordinator preferences after a temporary recording session</summary>

```ts
await configurePipelineAudioSession({ keepActiveWhenIdle: false });
// ... run recording + playback workflow ...
await clearPipelineAudioRoutePreference();
const state = await getPipelineAudioSessionState();
console.log(state.preferredInputDeviceId, state.preferredOutputDeviceId);
```

</details>

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.


## iOS session reconciliation

The coordinator also reports session events to the mic capture: interruption begin and end, media-services reset and settled route changes (device added or removed, preferred input applied). The capture reacts to them (pause, rebuild, report); the coordinator itself never touches the capture.

On iOS the coordinator applies category, mode, options, activation and route preference only where the live `AVAudioSession` differs from the wanted configuration, and never re-activates a session it already activated. Route-change notifications caused by the SDK itself (category change, override, route configuration change) are ignored while the live category still matches the wanted one; if another component changed the category away, the session is re-applied, at most three times in three seconds so that two components never fight in a loop. The remaining notifications (device appeared or vanished, wake from sleep) are coalesced into one reconcile after a short delay. All `AVAudioSession` calls of the coordinator run on its serial queue. The device log shows `route change #N ... reconcile #M (session calls so far: K)` lines (NSLog) so the rate is visible.
