# Native diagnostics

SDK-wide **last-activity ring buffer** with **POSIX signal handlers** on Android and iOS. When the process receives `SIGSEGV`, `SIGABRT`, `SIGBUS`, or `SIGFPE`, the buffer is dumped to the platform log before chaining to any previously installed handler (e.g. Firebase Crashlytics).

## Defaults

- **On by default** when `libsherpaonnx` / the SherpaOnnx pod loads (no JS init required).
- Ring buffer records native activity from instrumented paths (`audio.decode`, `stt.detect`, `module.init`, …).
- `configureNativeDiagnostics({ enabled: false })` disables new `Record()` entries.
- Signal handler install is decided during native init. Current Android/iOS builds auto-init with handlers enabled in a library constructor, and there is no uninstall path.

## Platform parity

| Concern | Android | iOS |
|---------|---------|-----|
| Crash dump channel | logcat tag `SherpaNativeDiag` | stderr prefix `SherpaNativeDiag:` + `os_log` subsystem `com.sherpaonnx.diag` |
| Live trail on `Record()` | logcat INFO | `os_log` INFO |
| Signal handler | `sigaction` + chain | same |
| Snapshot API | TurboModule JSON | same |

## Reading logs

**Android**

```bash
adb logcat -s SherpaNativeDiag:*
```

Also scan the main buffer around `Fatal signal` — the diagnostic dump often appears **just before** the RenderThread/GPU stack.

**iOS**

```bash
log stream --predicate 'subsystem == "com.sherpaonnx.diag"'
```

Or Xcode → Devices → Open Console. Look for `SherpaNativeDiag:` on stderr near the crash.

## JS API

```ts
import {
  getNativeDiagnosticSnapshot,
  configureNativeDiagnostics,
} from 'react-native-sherpa-onnx/diagnostics';

const snap = await getNativeDiagnosticSnapshot();
// { enabled, signalHandlerInstalled, entries: [{ seq, domain, phase, threadName, ... }] }

await configureNativeDiagnostics({ enabled: false }); // stop recording new entries
```

Snapshot JSON writes control characters as Unicode escapes (for example, a newline is `\u000a`). The parsed string contains the original control characters. Fixed-size fields truncate at UTF-8 character boundaries. Malformed input bytes appear as the replacement character (U+FFFD).

### `setDebugOomInjection(targets)`

```ts
function setDebugOomInjection(
  targets: DebugOomInjectionTarget | readonly DebugOomInjectionTarget[] | null
): Promise<boolean>;
// DebugOomInjectionTarget = { module: DebugOomInjectionModule; phase?: 'run' | 'init' | 'both' }
```

```ts
import { setDebugOomInjection } from 'react-native-sherpa-onnx/diagnostics';

await setDebugOomInjection({ module: 'stt', phase: 'init' }); // next STT init throws bad_alloc
await setDebugOomInjection(null); // clear
```

Switches the debug OOM fault injection (see [memory-and-models.md](./memory-and-models.md#testing-out-of-memory-handling)) at runtime, on Android and iOS alike. `module` is one of `stt`, `tts`, `enhancement`, `separation`, `audio_tagging`, `language_id`, `punctuation`, `speaker_embedding`, `alignment`, `diarization`, `vad`, `kws`, `ocr`, `all`; `phase` defaults to `run`. An unknown module or phase rejects with `DIAGNOSTICS_OOM_INJECTION_INVALID_ARGUMENT`. `null` clears the override, `[]` switches injection off even when the Android system property / iOS environment variable is set. While an override is set it wins over the property / variable.

**Debug builds only.** The injection is not compiled into release builds: there the call does nothing and resolves `false`. It resolves `true` when the injection is available in this build.

### `setDebugQnnSimulation(simulation)` and `getDebugQnnSimulation()`

```ts
function setDebugQnnSimulation(simulation: DebugQnnSimulation | null): Promise<boolean>;
function getDebugQnnSimulation(): Promise<string>;
```

```ts
await setDebugQnnSimulation({ soc: 'SM8650', manufacturer: 'QTI', api: 34, runtime: 'ok' });
```

Debug-only. Replaces the SoC facts `getQnnDeviceInfo` reads and the answer of `probeQnnRuntime` / `prepareQnnRuntime` (`soc`, `manufacturer`, `api`, `runtime`), so QNN code paths run without a Snapdragon. Resolves `true` when available (a debuggable Android app built without `NDEBUG`), `false` otherwise (release builds, iOS), and then nothing is simulated. `null` clears. A bad field rejects with `DIAGNOSTICS_QNN_SIMULATION_INVALID_ARGUMENT`, a native failure with `DIAGNOSTICS_QNN_SIMULATION_FAILED`. `getDebugQnnSimulation()` returns the spec in effect (`''` when off). See [execution-providers.md](./execution-providers.md#qnn-test-simulation).

---

### `getDebugOomInjection()`

```ts
function getDebugOomInjection(): Promise<string | null>;
```

```ts
const spec = await getDebugOomInjection(); // 'stt:init' or null
```

The spec in effect (override, else property / variable) for display; `null` when off or in a release build.

## Domain convention

Use `domain.phase` with short literals, no file paths in `detail`:

- `audio.decode` — `ffmpeg_start`, `open_fail`, `ffmpeg_end`, `guard_open_fail`
- `module.init` — `libs_loaded`
- `stt.detect` — `start`, `end`

## Crashlytics (host app, phase 2)

Call `getNativeDiagnosticSnapshot()` after a non-fatal or on next launch and attach compact fields as custom keys. The signal-handler dump remains the primary tool for **delayed UI-thread crashes** where the tombstone does not show native SDK frames.

## Limitations

- **Mach exceptions** on iOS are not handled in v1 (POSIX signals only).
- `.ips` / Play Console stacks may still show UI/GPU threads; use device logs for the `SherpaNativeDiag` block.
- Handler chaining: init SherpaOnnx before or alongside other crash SDKs; current builds do not support uninstalling handlers after library load.

## Privacy

Details are sanitized: no full filesystem paths, only basenames or `key=value` flags.

## Types

- `NativeDiagnosticEntry`, `NativeDiagnosticSnapshot` — A ring-buffer entry and the snapshot returned by `getNativeDiagnosticSnapshot`.
- `DebugOomInjectionPhase` — Select init, run, or both for debug OOM injection.
- `DebugQnnSimulationRuntime` — Simulated runtime state accepted by the debug QNN control.

## Error codes

- Import `DiagnosticsErrorCode` as a type from `react-native-sherpa-onnx/diagnostics` for the corresponding code strings.

| Code | Meaning |
| --- | --- |
| `DIAGNOSTICS_CONFIGURE_FAILED` | Configuring the native diagnostics failed. |
| `DIAGNOSTICS_OOM_INJECTION_FAILED` | Arming or disarming the out-of-memory injection failed. |
| `DIAGNOSTICS_OOM_INJECTION_INVALID_ARGUMENT` | The out-of-memory injection module name is not known. |
| `DIAGNOSTICS_QNN_SIMULATION_FAILED` | Changing the QNN simulation failed. |
| `DIAGNOSTICS_QNN_SIMULATION_INVALID_ARGUMENT` | The QNN simulation setting is invalid, or the build has no simulation. |
| `DIAGNOSTICS_SNAPSHOT_FAILED` | Reading the native diagnostics snapshot failed. |
