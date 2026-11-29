# Execution Providers

Hardware acceleration support for ONNX Runtime: QNN (Qualcomm NPU), NNAPI, XNNPACK (Android), and Core ML (iOS).

**Import path:** `react-native-sherpa-onnx/provider` (native checks below). For a one-shot native init smoke test, use `testSherpaInit` from `react-native-sherpa-onnx`.

---

## Table of Contents

- [Overview](#overview)
- [Quick Start](#quick-start)
- [API Reference](#api-reference)
  - [AccelerationSupport](#accelerationsupport)
  - [getQnnSupport()](#getqnnsupportmodelbase64)
  - [getDeviceQnnSoc()](#getdeviceqnnsoc)
  - [getNnapiSupport()](#getnnapisupportmodelbase64)
  - [getXnnpackSupport()](#getxnnpacksupportmodelbase64)
  - [getCoreMlSupport()](#getcoremlsupportmodelbase64)
  - [getAvailableProviders()](#getavailableproviders)
- [Per-Backend Behavior](#per-backend-behavior)
- [Init fallback and `executionProvider`](#init-fallback-and-executionprovider)
- [Run failures: `<MODULE>_PROVIDER_FAILED`](#run-failures-module_provider_failed)
- [Core ML options and cache](#core-ml-options-and-cache)
- [QNN Runtime Library Setup](#qnn-runtime-library-setup)
- [Detailed Examples](#detailed-examples)
- [Troubleshooting & Tuning](#troubleshooting--tuning)
- [See Also](#see-also)

---

## Overview

| Feature | Status | Notes |
| --- | --- | --- |
| QNN (Qualcomm NPU) | ✅ | Android only — SM8xxx SoCs (SM8850, SM8750, SM8550, …) |
| NNAPI | ✅ | Android only — `hasAccelerator` ≠ `canInit` (see table) |
| XNNPACK | ✅ | Android (iOS: see `getXnnpackSupport()`) — CPU-optimized |
| Core ML | ✅ | iOS only — iOS 15+ (ONNX Runtime 1.28); the SDK requires iOS 15.1 |
| Provider list | ✅ | `getAvailableProviders()` — compiled ONNX Runtime EPs |
| SoC detection | ✅ | `getDeviceQnnSoc()` — Android 12+ |

All `get*Support()` methods return the same `AccelerationSupport` shape. Use `provider` in the options of any engine (`createStt()`, `createTts()`, `createOcr()`, …) to select a backend. The engine reports the provider it was created with as `engine.executionProvider` (see [Init fallback](#init-fallback-and-executionprovider)).

---

## Quick start

```typescript
import { getCoreMlSupport, getXnnpackSupport } from 'react-native-sherpa-onnx/provider';
import { createStt } from 'react-native-sherpa-onnx/stt';
import { Platform } from 'react-native';

// Can this device create a session with the provider at all?
const support =
  Platform.OS === 'ios' ? await getCoreMlSupport() : await getXnnpackSupport();
const provider = support.canInit ? (Platform.OS === 'ios' ? 'coreml' : 'xnnpack') : 'cpu';

const stt = await createStt({ modelSource, provider });
stt.executionProvider; // the provider the engine was created with ('cpu' after an init fallback)
```

An accelerator can change both the speed and the output of a model, and both depend on the model, the OS version and the device. Validate your own models on the target devices before you enable a provider.

---

## API reference

### `AccelerationSupport`

```ts
export type AccelerationSupport = {
  providerCompiled: boolean;  // ORT execution provider was compiled in
  hasAccelerator: boolean;    // Hardware is present (NPU, ANE, etc.)
  canInit: boolean;           // A test session with this EP succeeded
};
```

All `get*Support()` methods return this shape.

- **`providerCompiled`** — The EP is available in the ONNX Runtime build
- **`hasAccelerator`** — The device has the required hardware
- **`canInit`** — A test session initialized successfully with this EP

The optional `modelBase64` parameter lets you supply a custom test model (base64-encoded ONNX). When omitted, the SDK uses an embedded minimal test model.

---

### `getQnnSupport(modelBase64?)`

```ts
function getQnnSupport(modelBase64?: string): Promise<AccelerationSupport>;
```

QNN (Qualcomm AI Engine Direct). Android only; iOS returns all `false`.

Requires:
- Device with Qualcomm SM8xxx SoC
- QNN runtime libraries in the correct directory (see [QNN Runtime Library Setup](#qnn-runtime-library-setup))
- QNN-compatible model files (`.onnx` compiled for QNN, or QNN context binary)

---

### `getDeviceQnnSoc()`

```ts
function getDeviceQnnSoc(): Promise<{
  soc: string | null;
  isSupported: boolean;
}>;
```

Returns the device SoC identifier (e.g. `"SM8850"`) on Android 12+. `isSupported` is `true` when the SoC is SM8xxx (supported for QNN). iOS and older Android return `{ soc: null, isSupported: false }`.

Use `soc` for display and `isSupported` to auto-select QNN models in the download manager.

---

### `getNnapiSupport(modelBase64?)`

```ts
function getNnapiSupport(modelBase64?: string): Promise<AccelerationSupport>;
```

Android Neural Networks API. iOS returns all `false`.

> **Note:** `hasAccelerator` checks for NNAPI hardware support, but `canInit` may still fail if the model uses unsupported NNAPI ops. Always check `canInit` with your actual model if possible.

---

### `getXnnpackSupport(modelBase64?)`

```ts
function getXnnpackSupport(modelBase64?: string): Promise<AccelerationSupport>;
```

XNNPACK CPU-optimized provider. On iOS `providerCompiled` says whether the bundled ONNX Runtime has XNNPACK; `hasAccelerator` and `canInit` are `false` there.

`hasAccelerator` equals `providerCompiled` (no separate hardware — runs on CPU with optimized kernels).

---

### `getCoreMlSupport(modelBase64?)`

```ts
function getCoreMlSupport(modelBase64?: string): Promise<AccelerationSupport>;
```

Apple Core ML. iOS only; Android returns all `false`.

- `providerCompiled`: `CoreMLExecutionProvider` is in ONNX Runtime's provider list.
- `hasAccelerator`: the device has an Apple Neural Engine that third-party Core ML models can use. iOS 17+: Core ML's `availableComputeDevices`; before iOS 17: the hardware model (A12 and later: `iPhone11,x`+, `iPad8,x`+). Always `false` on the Simulator.
- `canInit`: a session with the SDK's Core ML options builds and **Core ML compiled a model** into the session's cache directory. The probe uses the model format the init fallback starts with on this OS (NeuralNetwork below iOS 17, ML Program from iOS 17). Without `modelBase64` the probe builds and runs an embedded fp32 MatMul + Add + Relu graph (448 bytes) and checks its output against cpu; with `modelBase64` it builds that model. ONNX Runtime moves nodes Core ML does not take to cpu without an error, so a session that builds alone is not counted.

```ts
const cml = await getCoreMlSupport();
// { providerCompiled: true, hasAccelerator: true, canInit: true }
```

---

### `getAvailableProviders()`

```ts
function getAvailableProviders(): Promise<string[]>;
```

List the execution providers of the bundled ONNX Runtime, as ONNX Runtime names them (e.g. `["CoreMLExecutionProvider", "CPUExecutionProvider"]` on iOS). Requires the ORT Java bridge from the `onnxruntime` AAR on Android; on iOS the SDK asks ONNX Runtime directly.

---

## Per-Backend Behavior

| Backend | Platform | `providerCompiled` | `hasAccelerator` | `canInit` |
| --- | --- | --- | --- | --- |
| **QNN** | Android | QNN EP compiled in ORT | SM8xxx SoC detected | Test session passes |
| **QNN** | iOS | `false` | `false` | `false` |
| **NNAPI** | Android | NNAPI EP compiled | NNAPI hardware present | Test session passes (op-dependent) |
| **NNAPI** | iOS | `false` | `false` | `false` |
| **XNNPACK** | Android | XNNPACK EP compiled | = `providerCompiled` | Test session passes |
| **XNNPACK** | iOS | XNNPACK in ONNX Runtime's list | `false` | `false` |
| **Core ML** | iOS | Core ML in ONNX Runtime's list | Neural Engine present (A12+) | Test session compiles a Core ML model |
| **Core ML** | Android | `false` | `false` | `false` |

---

## Init fallback and `executionProvider`

Every engine (STT, streaming STT, TTS, VAD, KWS, speaker embedding, audio tagging, punctuation, language ID, enhancement, separation, diarization, OCR, alignment) tries the requested `provider` in steps when it is created:

| Requested | Steps |
| --- | --- |
| `'cpu'` | `cpu` |
| `'coreml'`, iOS 17+ | Core ML with `ModelFormat=MLProgram` → Core ML with `ModelFormat=NeuralNetwork` → `cpu` |
| `'coreml'`, iOS 15–16 | Core ML with `ModelFormat=NeuralNetwork` → `cpu` |
| `'xnnpack'`, `'nnapi'` | the provider → `cpu` |
| `'qnn'` | `qnn` (QNN context binaries do not run on cpu) |

A step counts when the engine builds and, unless it is the last step, one warm-up run with a tiny synthetic input through the feature's own engine path succeeds: 0.3 s of silence for STT, streaming STT, VAD, KWS, enhancement, separation, audio tagging, language ID, alignment and streaming diarization; 1 s for speaker embedding; one window for offline diarization; a one-word text for TTS; a short sentence for punctuation; a blank 64×64 image for OCR (vision-language OCR stops after its first decode step). Zipvoice and Pocket TTS and VoxLock enhancement need reference audio, so they skip the warm-up; their creation still falls back. Only an error counts: a warm-up that produces no output does not fail a step. On `cpu` as the last step there is no warm-up, so a cpu init costs what it did before.

Below iOS 17 the ML Program step is left out: on iOS 16 Core ML can end the process while it loads an ML Program, and no fallback can catch that. A `ModelFormat` in a `coreml:<file>` (see [Core ML options](#core-ml-options-and-cache)) replaces the first step on every iOS version.

A failed step writes one log line (tag `SherpaOnnx:ort`, logcat on Android, the unified log on iOS):

```
Failed to enable CoreML (ModelFormat=MLProgram) for tts: <error>. Fallback to ModelFormat=NeuralNetwork
Failed to enable CoreML (ModelFormat=NeuralNetwork) for tts: warm-up run: <error>. Fallback to cpu
```

The engine reports the provider it was created with:

```ts
const tts = await createTts({ modelSource, provider: 'coreml' });
tts.executionProvider; // 'coreml', or 'cpu' after the fallback
```

`executionProvider` uses the same names as the `provider` option (`ExecutionProvider` type in `react-native-sherpa-onnx/provider`). It is the provider the engine was created with: the provider of the step that won. It does not say how much of the model runs there: ONNX Runtime runs the nodes a provider does not take on cpu without an error, and Core ML can take none of a model's nodes. Where the nodes run is in the log: the SDK's own sessions (OCR, alignment, pyannote, sortformer) log it (`CoreML <session>: ... partitions=P nodes=M of N`); for the other engines, `LogSeverityLevel=1` in a `coreml:<file>` makes ONNX Runtime log it. A requested provider that ONNX Runtime does not list (`getAvailableProviders()`), or a name no engine knows, is planned and reported as `cpu`. Accurate alignment returns `executionProvider` in the `alignTextToAudio` result.

**Failure markers.** When a Core ML step fails (create or warm-up) and a later step wins, the SDK writes `failed-step.txt` into that step's cache directory. Later inits on the same OS version and build, with the same sherpa-onnx build, skip the step and log it:

```
Skipping CoreML (ModelFormat=NeuralNetwork) for tts: it failed before on this OS (warm-up: <error>). Fallback to cpu
```

The cache directory is keyed by the model files, the ONNX Runtime version and the Core ML options, so a changed model, runtime or option tries the step again; so does a different OS version or build, or a different sherpa-onnx build. Deleting the cache directory deletes the markers. A failure after init (`<MODULE>_PROVIDER_FAILED`) writes no marker.

Not covered by the warm-up: a model that passes the tiny input and fails or hangs on real input, a model that runs but gives a different result than on cpu (for example an empty transcript), and a Core ML failure that aborts the process while it loads a model. Check the output of the features you use on the target devices.

---

## Run failures: `<MODULE>_PROVIDER_FAILED`

After init, a run that fails while the engine was created with a provider other than cpu rejects with `<MODULE>_PROVIDER_FAILED` (`STT_PROVIDER_FAILED`, `TTS_PROVIDER_FAILED`, `OCR_PROVIDER_FAILED`, …; each module's `ErrorCode` table has `PROVIDER_FAILED`). The message ends with `(execution provider <name>)` and `error.userInfo.provider` names the provider. Re-create the engine with `provider: 'cpu'` to continue:

```ts
try {
  await tts.synthesize(textIn, audioOut);
} catch (e: any) {
  if (e.code === TtsErrorCode.PROVIDER_FAILED) {
    await tts.destroy();
    tts = await createTts({ modelSource, provider: 'cpu' });
  }
}
```

Only a failure of the engine run itself maps to `PROVIDER_FAILED`. The same failure on cpu keeps the module's usual code (`STT_TRANSCRIBE_FAILED`, `TTS_GENERATE_FAILED`, …), and so do, on every provider, a call after `destroy()`, invalid input and a missing buffer or instance. Out-of-memory keeps its `<MODULE>_OUT_OF_MEMORY` code on every provider. Streaming and live pipelines that fail this way complete with the same code and `userInfo.provider`.

---

## Core ML options and cache

The SDK builds one Core ML option map per model set. The SDK's own ONNX Runtime sessions (OCR, alignment, pyannote, sortformer) apply all of it. The other engines run in sherpa-onnx and get it through sherpa-onnx's `coreml:<config file>` provider string; the bundled sherpa-onnx (v2.0.1) applies only the file's session keys and appends Core ML with its default options (NeuralNetwork, compute units `ALL`, no model cache). For those engines the keys below take effect only with a sherpa-onnx build that forwards Core ML options, and on iOS 17+ their ML Program step runs as NeuralNetwork.

| Key | Value |
| --- | --- |
| `ModelFormat` | `MLProgram` on iOS 17+ (`NeuralNetwork` is the fallback step); `NeuralNetwork` on iOS 15–16 |
| `MLComputeUnits` | `ALL`; `CPUAndNeuralEngine` (iOS 16+), `CPUAndGPU`, `CPUOnly` on request |
| `ModelCacheDirectory` | `<Caches>/sherpa-onnx/coreml/<fingerprint>` |

The fingerprint covers the model files (path, size, modification time), the ONNX Runtime version and the other options, because ONNX Runtime never invalidates a compiled model by itself. For a session that applies `ModelCacheDirectory`, the first init of a model converts and compiles it; later inits load the compiled model from the cache. A session without the cache converts and compiles on every init. Loading a compiled model and the warm-up run still cost time on every init, so an init with Core ML can take longer than one with cpu. The OS may purge Caches; that costs one recompile.

To choose other values, pass `provider: 'coreml:<path to a file>'` with `key=value` lines (`#` starts a comment). Its Core ML keys replace the SDK's values; `CPUAndNeuralEngine` becomes `ALL` below iOS 16. Session keys work as in sherpa-onnx (`LogSeverityLevel`, `GraphOptimizationLevel`, `SessionConfig.<key>`):

```
ModelFormat=NeuralNetwork
MLComputeUnits=CPUAndNeuralEngine
LogSeverityLevel=1
```

A file that cannot be read logs and uses cpu. Full key list: [ONNX Runtime CoreML Execution Provider](https://onnxruntime.ai/docs/execution-providers/CoreML-ExecutionProvider.html). Each of the SDK's own Core ML sessions logs where its nodes run (`CoreML <session>: CoreML (ModelFormat=…) partitions=P nodes=M of N`).

---

## QNN Runtime Library Setup

QNN requires Qualcomm's runtime shared libraries at a specific path on device. The SDK looks for them in the app's native library directory.

**Directory listing (typical files):**

```
libQnnHtp.so
libQnnHtpV75Stub.so (or V73, V68 — depends on SoC)
libQnnSystem.so
libQnnHtpPrepare.so
libQnnHtpProfilingReader.so (optional)
```

**Setup approaches:**

1. **Download Manager** — Download the `Qnn` model category which includes the runtime libs:
   ```typescript
   import { ModelCategory, downloadModel } from 'react-native-sherpa-onnx/download';
   await downloadModel(ModelCategory.Qnn, 'qnn-libs-sm8xxx');
   ```

2. **Bundle in APK** — Place `.so` files in `android/app/src/main/jniLibs/arm64-v8a/`

3. **Manual extraction** — Extract from the Qualcomm AI Engine Direct SDK

**License compliance:** QNN runtime libraries are subject to Qualcomm's license terms. Ensure your distribution complies with the applicable license.

---

## Detailed Examples

### Providers that can init on this device

```typescript
import { Platform } from 'react-native';
import {
  getQnnSupport,
  getNnapiSupport,
  getXnnpackSupport,
  getCoreMlSupport,
} from 'react-native-sherpa-onnx/provider';

// canInit says a session can be created; it says nothing about speed or output.
async function providersThatCanInit(): Promise<string[]> {
  const checks =
    Platform.OS === 'ios'
      ? { coreml: getCoreMlSupport }
      : { qnn: getQnnSupport, nnapi: getNnapiSupport, xnnpack: getXnnpackSupport };
  const out = ['cpu'];
  for (const [id, check] of Object.entries(checks)) {
    if ((await check()).canInit) out.push(id);
  }
  return out; // e.g. offer these in a picker
}
```

### Check QNN SoC and show in UI

```typescript
import { getDeviceQnnSoc, getQnnSupport } from 'react-native-sherpa-onnx/provider';

const { soc, isSupported } = await getDeviceQnnSoc();

if (isSupported) {
  const qnn = await getQnnSupport();
  console.log(`SoC: ${soc}, QNN ready: ${qnn.canInit}`);
  // Show QNN toggle in settings
} else {
  console.log('QNN not supported on this device');
}
```

### List all providers

```typescript
import { getAvailableProviders } from 'react-native-sherpa-onnx/provider';

const providers = await getAvailableProviders();
console.log('Available EPs:', providers);
// e.g. ["CPU", "NNAPI", "QNN", "XNNPACK"]
```

---

## Troubleshooting & Tuning

| Issue | Solution |
| --- | --- |
| `canInit` false for QNN | Check that QNN runtime `.so` files are in jniLibs and the SoC is SM8xxx |
| `canInit` false for NNAPI | Model may use unsupported ops — test with `modelBase64` of your actual model |
| Provider not in `getAvailableProviders()` | The EP was not compiled into the ORT build; check your `onnxruntime` AAR variant |
| `dlopen` / missing `OrtGetApiBase` on Android | `libonnxruntime4j_jni.so` and `libonnxruntime.so` must be from the **same** ORT release. Both come from `com.xdcobra.sherpa:onnxruntime` (sherpa-onnx AAR does not ship `libonnxruntime.so`). Clean/rebuild so `jniLibs` refresh; see `prebuilt-download.gradle`. |
| Core ML `hasAccelerator` false on Simulator | The Simulator has no Neural Engine; Core ML runs on the Mac's CPU/GPU there and does not predict device behaviour — test on a physical device |
| `engine.executionProvider` is `'cpu'` although `'coreml'` was requested | A step failed or was skipped by a failure marker (see the `SherpaOnnx:ort` log line) |
| QNN models crash | Re-export the QNN context binary for the exact SoC family; mismatched HTP versions crash |

**Unsupported hardware:**
- RK35xx (Rockchip) — no QNN/NNAPI acceleration
- Ascend NPU — not supported by ONNX Runtime mobile

**Performance tips:**

- QNN runs only on supported Qualcomm devices with context binaries built for that SoC family
- NNAPI and XNNPACK may not accelerate all ops — the runtime falls back to CPU per-op
- Core ML: the first init of a model compiles it (cached for later inits); measure init and run time per model on the target devices
- Always measure latency with your specific model — `canInit` doesn't guarantee speed improvement

## Example app


| ![Settings: QNN, NNAPI and XNNPACK support check buttons](./images/example/settings_1.png) | ![Settings: QNN and NNAPI check results with providerCompiled and canInit](./images/example/settings_2.png) | ![Settings: XNNPACK and Core ML results and the list of available providers](./images/example/settings_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Settings screen with execution provider diagnostics — left: the app and SDK version with the QNN, NNAPI and XNNPACK check buttons; middle: the QNN and NNAPI check results; right: the XNNPACK and Core ML check results and the available execution providers list.*


The monorepo example exposes **Settings** (provider diagnostics) as a developer showcase for execution-provider checks. See [example/README.md](../example/README.md#settings-and-provider-diagnostics).

---

## See also

- [STT](stt-offline.md) — `provider` option in `createStt()`
- [TTS](tts-offline.md) — `provider` option in `createTts()`
- [OCR](ocr-offline.md) — `provider` option in `createOcr()`
- [Alignment](alignment-offline.md) — `provider` option on accurate `alignTextToAudio`
- [Diarization streaming](diarization-streaming.md) — `provider` option in `createStreamingDiarization()`
- [VAD](vad-streaming.md), [KWS](kws-streaming.md), [Punctuation](punctuation-offline.md), [Enhancement](enhancement-offline.md), [Separation](separation-offline.md), [Audio tagging](audio-tagging-offline.md), [Language ID](language-identification-offline.md), [Speaker identification](speaker-identification-offline.md), [Diarization](diarization-offline.md), [STT streaming](stt-streaming.md) — `provider` option of each engine
- [Download Manager](download-manager.md) — QNN model category
- [Model Setup](model-setup.md) — Model discovery and paths

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.

