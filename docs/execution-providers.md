# Execution Providers

Hardware acceleration support for ONNX Runtime: QNN (Qualcomm NPU), NNAPI (Android), XNNPACK (Android and iOS), and Core ML (iOS).

**Import path:** `react-native-sherpa-onnx/provider` (native checks below). For a one-shot native init smoke test, use `testSherpaInit` from `react-native-sherpa-onnx`.

---

## Table of Contents

- [Overview](#overview)
- [Quick Start](#quick-start)
- [API Reference](#api-reference)
  - [AccelerationSupport](#accelerationsupport)
  - [getQnnSupport()](#getqnnsupportmodelbase64-provider)
  - [getDeviceQnnSoc()](#getdeviceqnnsoc)
  - [getNnapiSupport()](#getnnapisupportmodelbase64-provider)
  - [getXnnpackSupport()](#getxnnpacksupportmodelbase64-provider)
  - [getCoreMlSupport()](#getcoremlsupportmodelbase64-provider)
  - [getAvailableProviders()](#getavailableproviders)
- [Per-Backend Behavior](#per-backend-behavior)
- [Provider requests, attempts and `executionProvider`](#provider-requests-attempts-and-executionprovider)
- [Errors: `<MODULE>_PROVIDER_FAILED`](#errors-module_provider_failed)
- [Core ML options](#core-ml-options)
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
| XNNPACK | ✅ | Android and iOS, wherever the ONNX Runtime build lists it — CPU-optimized |
| Core ML | ✅ | iOS only — iOS 15+ (ONNX Runtime 1.28); the SDK requires iOS 15.1 |
| Provider list | ✅ | `getAvailableProviders()` — compiled ONNX Runtime EPs |
| SoC detection | ✅ | `getDeviceQnnSoc()` — Android 12+ |

All `get*Support()` methods return the same `AccelerationSupport` shape. Use `provider` in the options of any engine (`createStt()`, `createTts()`, `createOcr()`, …) to select a backend. `provider` is a string (exactly one attempt) or a list (tried in order). The engine reports the attempt that created it as `engine.executionProvider` and every attempt as `engine.providerAttempts` (see [Provider requests](#provider-requests-attempts-and-executionprovider)).

---

## Quick start

```typescript
import { getCoreMlSupport, getXnnpackSupport } from 'react-native-sherpa-onnx/provider';
import { createStt } from 'react-native-sherpa-onnx/stt';
import { Platform } from 'react-native';

// Can this device create a session with the provider at all?
const support =
  Platform.OS === 'ios' ? await getCoreMlSupport() : await getXnnpackSupport();
const accelerator = Platform.OS === 'ios' ? 'coreml' : 'xnnpack';

// A list is tried in order; nothing is added, so put 'cpu' last when you want it.
const stt = await createStt({
  modelSource,
  provider: support.canInit ? [accelerator, 'cpu'] : 'cpu',
});
stt.executionProvider; // the attempt that created the engine, e.g. 'cpu'
stt.providerAttempts; // every attempt: provider, outcome, reason, message, durationMs
```

An accelerator can change both the speed and the output of a model, and both depend on the model, the OS version and the device. Validate your own models on the target devices before you enable a provider.

---

## API reference

### `AccelerationSupport`

```ts
export type AccelerationSupport = {
  providerCompiled: boolean; // ONNX Runtime lists the provider
  hasAccelerator: boolean;   // the device has the hardware (NPU, GPU, Neural Engine)
  canInit: boolean;          // a session builds, the provider took a node, the output matches cpu
  reason?: AccelerationProbeReason; // why canInit is false
  message?: string;                 // one line of detail for reason
};
```

All `get*Support()` methods return this shape. One native probe answers them on both platforms.

- **`providerCompiled`**: the provider's execution provider is in the ONNX Runtime build.
- **`hasAccelerator`**: the device has the hardware the provider is for. NNAPI: a GPU or accelerator in the NNAPI device list (Android 10+, `false` below). QNN: the Hexagon backend can be created. Core ML: a Neural Engine. XNNPACK: equal to `providerCompiled` (it is a CPU library).
- **`canInit`**: all three of the checks below hold. It is a device- and provider-level answer about one model: the probed one. It never covers runs of your engines.
- **`reason`**: the first check that failed. The pre-check reasons are the ones of `ProviderAttemptReason` (`unknown_provider`, `platform`, `not_compiled`, `os_version`, `options_rejected`), then `create_failed`, `out_of_memory`, `no_nodes`, `placement_unknown`, `run_failed` and `output_mismatch`.

```mermaid
flowchart TD
  A[get*Support] --> B{pre-check: platform, OS version,<br/>ONNX Runtime list, options file<br/>QNN: its own shorter pre-check}
  B -- fails --> X[canInit false, reason from the pre-check]
  B -- passes --> BL[cpu baseline: build, run, keep outputs, destroy]
  BL --> C{provider session builds}
  C -- no --> X2[create_failed / out_of_memory]
  C -- yes --> D{provider took at least one node}
  D -- ONNX Runtime cannot tell --> X5[placement_unknown]
  D -- no --> X3[no_nodes]
  D -- yes --> F{cpu baseline available}
  F -- no --> SK[output check skipped, canInit true on placement alone]
  F -- yes --> E{output equals cpu within tolerance}
  E -- no --> X4[output_mismatch / run_failed]
  E -- yes --> OK[canInit true]
```

How the checks work:

- **Placement.** ONNX Runtime runs every node the provider cannot take on cpu without an error, so a session that builds proves nothing. The probe asks ONNX Runtime which provider took which node and requires at least one for the provider.
- **Output.** The probe runs the model once on cpu and once on the provider with the same synthetic input (floats from a fixed pattern, dynamic dimensions of 1, integers and booleans 0) and compares the outputs. Floats may differ by 1e-2 absolute plus 1e-2 relative (accelerators run in fp16), integers must be equal. A model that cannot run on cpu with synthetic inputs (a context binary, an input type the probe cannot make) skips this check; the placement check still applies.
- **Cost and memory.** The probe builds the model twice (cpu baseline, then the provider) and runs each once, but never holds two loaded copies: the cpu session is destroyed before the provider's is built, so the peak is one load of the model plus its bytes. With the built-in model (a few hundred bytes) that is a few milliseconds plus the provider's own compile time; with `modelBase64` it is the load time of that model, twice.
- **No caching.** The SDK does not cache probe results; every call builds the model again (Core ML compiles it every time). Cache the answer in your app.
- **The probe runs your model.** With `modelBase64` the probe runs that model once on cpu and once on the provider. A provider that aborts the process at run time on that model (an OS-level crash, not an error) aborts the app inside `get*Support`; nothing can catch that. Keep probes of models you have not run on that provider before out of the first-launch path.
- **Invalid input.** An undecodable `modelBase64` rejects with `PROVIDER_<QNN|NNAPI|XNNPACK|COREML>_PROBE_FAILED` on both platforms.

`canInit` says what a session of **this model** does on **this device** with this provider. It does not say that another model, another input shape or a long run works: engines can still fail or place their nodes differently. For an engine, `providerAttempts` and `PROVIDER_FAILED` stay the truth.

Every probe takes the same two optional parameters:

- `modelBase64`: the model whose session is probed (base64 ONNX file). Without it the SDK uses its built-in model (`y = Relu(Gemm(x, W, B))`, float32).
- `provider`: `'<name>'` or `'<name>:<file>'`, the entries the `provider` option of an engine takes, read by the same parser. The name must be the probed provider, otherwise the call rejects with `PROVIDER_INVALID_REQUEST`.

```ts
// Does Core ML take the model with ML Program?
const support = await getCoreMlSupport(modelBase64, 'coreml:/path/mlprogram.config');
```

---

### `getQnnSupport(modelBase64?, provider?)`

```ts
function getQnnSupport(modelBase64?: string, provider?: string): Promise<AccelerationSupport>;
```

QNN (Qualcomm AI Engine Direct). Android only; iOS answers `reason: 'platform'`.

Requires:
- Device with Qualcomm SM8xxx SoC
- QNN runtime libraries in the correct directory (see [QNN Runtime Library Setup](#qnn-runtime-library-setup))
- QNN-compatible model files (`.onnx` compiled for QNN, or QNN context binary)

Without `modelBase64` the probe uses a QNN context-binary test model. QNN is probed as before; the SDK's own sessions and engines do not select it yet.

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

### `getNnapiSupport(modelBase64?, provider?)`

```ts
function getNnapiSupport(modelBase64?: string, provider?: string): Promise<AccelerationSupport>;
```

Android Neural Networks API. iOS answers `reason: 'platform'`. Below Android API 27, `canInit` is `false` with `reason: 'os_version'`.

```ts
const nn = await getNnapiSupport(undefined, 'nnapi:/path/nnapi.config'); // NNAPI_FLAG_* keys
```

`hasAccelerator` comes from the NNAPI device list and is independent of `canInit`: a device with only the reference cpu implementation has no accelerator, and a device with one can still fail `canInit` for a model whose operators NNAPI does not take. Check `canInit` with your own model.

---

### `getXnnpackSupport(modelBase64?, provider?)`

```ts
function getXnnpackSupport(modelBase64?: string, provider?: string): Promise<AccelerationSupport>;
```

XNNPACK CPU-optimized provider. It is available wherever the ONNX Runtime build lists `XnnpackExecutionProvider`: the shipped Android and iOS builds do. On a build without it, `providerCompiled` is `false` and `reason` is `'not_compiled'`.

On iOS the sherpa-onnx engines append XNNPACK with ONNX Runtime's defaults when the list has it (`session.cc`: `AppendExecutionProvider("XNNPACK")`), and fall back to cpu with a log line when it does not. The keys of an `xnnpack:<file>` provider file are not forwarded by the bundled sherpa-onnx; the SDK's own sessions apply them.

`hasAccelerator` equals `providerCompiled` (no separate hardware: it runs on cpu with optimized kernels).

---

### `getCoreMlSupport(modelBase64?, provider?)`

```ts
function getCoreMlSupport(modelBase64?: string, provider?: string): Promise<AccelerationSupport>;
```

Apple Core ML. iOS only (iOS 15.1+); Android answers `reason: 'platform'`.

- `providerCompiled`: `CoreMLExecutionProvider` is in ONNX Runtime's provider list.
- `hasAccelerator`: the device has an Apple Neural Engine that third-party Core ML models can use. iOS 17+: Core ML's `availableComputeDevices`; before iOS 17: the hardware model (A12 and later: `iPhone11,x`+, `iPad8,x`+). Always `false` on the Simulator.
- `canInit`: a session with `provider` (plain `'coreml'`: ONNX Runtime's defaults) builds, Core ML took at least one node and its output equals cpu's.

```ts
const cml = await getCoreMlSupport();
// { providerCompiled: true, hasAccelerator: true, canInit: true }
```

---

### `getAvailableProviders()`

```ts
function getAvailableProviders(): Promise<string[]>;
```

List the execution providers of the bundled ONNX Runtime. The same native code answers on both platforms, with the lower-case names the `provider` option takes: `cpu`, `xnnpack`, `nnapi`, `coreml`, `qnn` (e.g. `["coreml", "xnnpack", "cpu"]` on iOS). `cpu` is always in the list. A provider this SDK does not know is listed by its ONNX Runtime name without the `ExecutionProvider` suffix, lower case.

---

## Per-Backend Behavior

| Backend | Platform | `providerCompiled` | `hasAccelerator` | `canInit` |
| --- | --- | --- | --- | --- |
| **QNN** | Android | QNN EP compiled in ORT | Hexagon (HTP) backend can be created | Session builds, QNN took a node, output matches |
| **QNN** | iOS | `false` | `false` | `false` (`platform`) |
| **NNAPI** | Android | NNAPI EP compiled | GPU or accelerator in the NNAPI device list (API 29+) | API 27+; session builds, NNAPI took a node, output matches |
| **NNAPI** | iOS | `false` | `false` | `false` (`platform`) |
| **XNNPACK** | Android, iOS | XNNPACK EP in ONNX Runtime's list | = `providerCompiled` | Session builds, XNNPACK took a node, output matches |
| **Core ML** | iOS | Core ML in ONNX Runtime's list | Neural Engine present (A12+) | Session builds, Core ML took a node, output matches |
| **Core ML** | Android | `false` | `false` | `false` (`platform`) |

---

## Provider requests, attempts and `executionProvider`

Every `create*` function (STT, streaming STT, TTS, VAD, KWS, speaker embedding, audio tagging, punctuation, language ID, enhancement, separation, diarization, OCR) and accurate alignment takes `provider?: ProviderRequest`:

```ts
type ProviderRequest = string | readonly string[]; // default 'cpu'
```

- A **string** is exactly one attempt. If it cannot create the engine, the create call rejects.
- A **list** is tried in order. The first attempt that creates the engine wins; later entries are not tried.
- **Nothing is added.** No `cpu` step follows a string or the end of a list, plain `'coreml'` is ONNX Runtime's default (NeuralNetwork format) on every iOS version, and a provider no engine knows is an unavailable attempt, never `cpu`. To fall back to cpu, put `'cpu'` last. To try ML Program first on a device that handles it, pass `['coreml:<file with ModelFormat=MLProgram>', 'coreml', 'cpu']`.

An entry is `'cpu'`, `'xnnpack'`, `'nnapi'`, `'coreml'`, `'qnn'` or `'<name>:<config file>'` (see [Provider config files](#core-ml-options)). An empty string, an empty list or an entry that is not a single-line string rejects with `PROVIDER_INVALID_REQUEST`.

### The pre-check

Before an attempt is built, the SDK checks it, and an attempt that cannot work here is reported without building anything:

| Check | Outcome |
| --- | --- |
| No engine knows the name | `unavailable` / `unknown_provider` |
| The provider is not for this platform (Core ML on Android; NNAPI and QNN on iOS) | `unavailable` / `platform` |
| The OS is too old (NNAPI below Android API 27, Core ML below iOS 15.1) | `unavailable` / `os_version` |
| ONNX Runtime does not list the provider, or the linked sherpa-onnx build compiled it out (NNAPI in sherpa-onnx engines of the android-21 prebuilt; the SDK's own sessions can still use NNAPI). QNN: the linked sherpa-onnx has no QNN compiled in, or the engine has no QNN implementation (sherpa-onnx has one only for speech recognition with some model kinds; the SDK's own sessions have none) | `unavailable` / `not_compiled` |
| The config file of any provider, `cpu:<file>` included, cannot be read or its path is empty (`'cpu:'`), ONNX Runtime rejects its keys (a scratch append on throw-away session options), or `MLComputeUnits=CPUAndNeuralEngine` on iOS below 16 | `failed` / `options_rejected` |

Then the engine is built. If that throws or returns nothing the attempt is `failed` / `create_failed`; the process running out of memory is `failed` / `out_of_memory` and ends the list (the create call rejects with the module's `<MODULE>_OUT_OF_MEMORY`). This includes an allocation failure that sherpa-onnx catches inside its create function, as long as it went through C++ `operator new`; one that bypasses it (ONNX Runtime's arena uses `malloc`) stays `create_failed` (see [memory-and-models.md](memory-and-models.md#out-of-memory-error-codes)). An accelerator's own "out of memory" (device memory) is not process memory: it is an ordinary failed attempt and the list moves on.

### `providerAttempts` and `executionProvider`

```ts
interface ProviderAttempt {
  provider: string;                 // as passed, including ':<file>'
  outcome: 'created' | 'unavailable' | 'failed';
  reason?: 'unknown_provider' | 'platform' | 'not_compiled' | 'os_version'
         | 'options_rejected' | 'create_failed' | 'out_of_memory';
  message?: string;                 // one line, at most 400 characters
  durationMs: number;               // time spent on this attempt
  model?: string;                   // engines of several models only (offline diarization)
}
```

An engine built from several models tries the request for each model and lists every model's attempts in the order they ran, each with `model` (offline diarization: `'segmentation'`, then `'embedding'`). Its `executionProvider` is the first model's created provider other than `'cpu'`, else `'cpu'`. An engine that shares an already created model (the speaker embedding model is shared per model, provider and thread count) reports the attempts that created it.

Every engine (and the result of accurate alignment) reports `providerAttempts: ProviderAttempt[]` in the order they were tried and `executionProvider`, the bare name of the attempt that created it (`'coreml'` for `'coreml:<file>'`):

```ts
const tts = await createTts({ modelSource, provider: ['coreml', 'cpu'] });
tts.executionProvider; // 'coreml', or 'cpu' when the Core ML attempt did not create the engine
tts.providerAttempts; // [{ provider: 'coreml', outcome: 'failed', reason: 'create_failed', ... }, { provider: 'cpu', outcome: 'created', ... }]
```

`executionProvider` does not say how much of the model runs there: ONNX Runtime runs the nodes a provider does not take on cpu without an error. The SDK's own sessions (OCR, alignment, pyannote, sortformer) log where their nodes run (`CoreML <session>: ... partitions=P nodes=M of N`, tag `SherpaOnnx:ort`); for the other engines, `LogSeverityLevel=1` (INFO) in the entry's file (`coreml:<file>`, `xnnpack:<file>`, ...) makes ONNX Runtime log its own summary of the session (`... number of nodes supported by ...`; at WARNING when the model is split into several partitions). Placement is a log only, not part of the API.

Nothing is kept across creates. Init runs no inference, and the create call does not cover a model that builds and then fails or hangs on real input, a model that runs but gives a different result than on cpu (for example an empty transcript), or a failure that aborts the process while a model loads. Check the output of the features you use on the target devices.

---

## Errors: `<MODULE>_PROVIDER_FAILED`

`<MODULE>_PROVIDER_FAILED` (`STT_PROVIDER_FAILED`, `TTS_PROVIDER_FAILED`, `OCR_PROVIDER_FAILED`, ...; each module's `ErrorCode` table has `PROVIDER_FAILED`) has `error.userInfo = { provider, phase, attempts? }`:

| `phase` | When | `userInfo` |
| --- | --- | --- |
| `'init'` | The create call: every attempt failed and the last one was not `cpu`. | `provider` is the last attempt, `attempts` lists all of them. |
| `'run'` | A run failed while the engine was created with a provider other than cpu. The message ends with `(execution provider <name>)`. | `provider` names it. |

The other create-time errors:

- `<MODULE>_INIT_FAILED` when the last attempt was `cpu` (a model problem). `error.userInfo.attempts` lists the attempts.
- `<MODULE>_OUT_OF_MEMORY` when the process ran out of memory. It ends the list.

```ts
try {
  tts = await createTts({ modelSource, provider: ['coreml'] });
} catch (e: any) {
  if (e.code === TtsErrorCode.PROVIDER_FAILED && e.userInfo?.phase === 'init') {
    tts = await createTts({ modelSource, provider: 'cpu' });
  }
}
// A run that fails under the accelerator: re-create the engine on cpu.
try {
  await tts.synthesize(textIn, audioOut);
} catch (e: any) {
  if (e.code === TtsErrorCode.PROVIDER_FAILED) {
    await tts.destroy();
    tts = await createTts({ modelSource, provider: 'cpu' });
  }
}
```

Only a failure of the engine run itself maps to `PROVIDER_FAILED`. The same failure on cpu keeps the module's usual code (`STT_TRANSCRIBE_FAILED`, `TTS_GENERATE_FAILED`, ...), and so do, on every provider, a call after `destroy()`, invalid input and a missing buffer or instance. Out of memory (the process, a typed `std::bad_alloc` or an allocation-failure text) keeps its `<MODULE>_OUT_OF_MEMORY` code on every provider and phase. In segment-based live pipelines (live-offline STT, TTS, enhancement, language ID, ...) a run that fails under a provider other than cpu stops the pipeline at once: it completes with `<MODULE>_PROVIDER_FAILED` and `userInfo` `{ provider, phase: 'run' }`, instead of running the later segments on the same provider.

---

## Core ML options

Plain `provider: 'coreml'` sets no Core ML option: everything is ONNX Runtime's default (NeuralNetwork format, compute units `ALL`, no model cache). To choose other values, pass `'coreml:<path to a file>'` with `key=value` lines (`#` starts a comment). `'nnapi:<file>'`, `'xnnpack:<file>'` and `'qnn:<file>'` use the same parser. Provider keys go to the execution provider, session keys work as in sherpa-onnx (`LogSeverityLevel`, `GraphOptimizationLevel`, `SessionConfig.<key>`):

```
ModelFormat=MLProgram
MLComputeUnits=CPUAndNeuralEngine
ModelCacheDirectory=/path/to/a/directory/for/this/model
LogSeverityLevel=1
```

The SDK's own ONNX Runtime sessions (OCR, alignment, pyannote, sortformer) apply every key of every provider's file. The other engines run in sherpa-onnx and get the whole entry: the session keys of the file apply there too. Their Core ML provider keys need a sherpa-onnx prebuilt that forwards Core ML provider options, and their NNAPI and XNNPACK provider keys need one that forwards those. The bundled sherpa-onnx (v2.0.1) does neither, so those engines run the provider with its defaults, and the SDK logs once which keys they ignore. For `qnn:<file>` the sherpa-onnx engines get plain `qnn`: their QNN path reads no provider file.

| Provider | Keys |
| --- | --- |
| `coreml` | `ModelFormat`, `MLComputeUnits`, `ModelCacheDirectory`, ... ([ONNX Runtime CoreML Execution Provider](https://onnxruntime.ai/docs/execution-providers/CoreML-ExecutionProvider.html)) |
| `nnapi` | `NNAPI_FLAG_USE_FP16`, `NNAPI_FLAG_USE_NCHW`, `NNAPI_FLAG_CPU_DISABLED`, `NNAPI_FLAG_CPU_ONLY` (`1` or `true` sets a flag) |
| `xnnpack` | `intra_op_num_threads` |
| `qnn` | the QNN provider options (`backend_path`, ...); the SDK adds no QNN behaviour |

**Compute units.** The SDK does not set `MLComputeUnits`, so the default `ALL` applies; set it in the `coreml:<file>` to choose:

| `MLComputeUnits` | Compute units |
| --- | --- |
| `ALL` | CPU, GPU and Neural Engine; Core ML chooses. The default when the key is not set. |
| `CPUAndGPU` | CPU and GPU |
| `CPUOnly` | CPU only |
| `CPUAndNeuralEngine` | CPU and Neural Engine. Core ML has it from iOS 16: on iOS 15.x the attempt is `failed` / `options_rejected` (the message names the iOS 16 requirement). The SDK never maps it to another value; to fall back, list another entry after it (for example `['coreml:<file with CPUAndNeuralEngine>', 'coreml', 'cpu']`). |

**Compiled models.** Without `ModelCacheDirectory`, Core ML converts and compiles the model on every init. With `ModelCacheDirectory` set in the file, ONNX Runtime keeps the compiled model in that directory and reuses it in later inits, also across app launches. ONNX Runtime does not detect a changed model: choosing the directory, invalidating it when the model, the options or the ONNX Runtime version change, and deleting it are the caller's job.

A file that cannot be read makes the attempt `failed` / `options_rejected`. Each of the SDK's own Core ML sessions logs where its nodes run (`CoreML <session>: CoreML (ModelFormat=...) partitions=P nodes=M of N`).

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

// canInit: a session of the probed model builds, the provider took a node and its output
// matches cpu. It says nothing about speed or about other models.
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
// e.g. ["cpu", "nnapi", "qnn", "xnnpack"]
```

---

## Troubleshooting & Tuning

| Issue | Solution |
| --- | --- |
| `canInit` false for QNN | Check that QNN runtime `.so` files are in jniLibs and the SoC is SM8xxx |
| `canInit` false for NNAPI | Read `reason`: `os_version` below Android API 27; `no_nodes` when the model's operators are not supported — test with `modelBase64` of your actual model |
| `canInit` false with `reason: 'no_nodes'` | The session built but the provider took no node (ONNX Runtime ran everything on cpu); the provider does not help this model |
| `canInit` false with `reason: 'output_mismatch'` | The provider's output differs from cpu's beyond fp16 tolerance; validate the model's output on that provider before you enable it |
| Provider not in `getAvailableProviders()` | The EP was not compiled into the ORT build; check your `onnxruntime` AAR variant (the list names are lower case: `xnnpack`, not `XnnpackExecutionProvider`) |
| `dlopen` / missing `OrtGetApiBase` on Android | `libonnxruntime.so` must come from the `com.xdcobra.sherpa:onnxruntime` release the SDK was built against (sherpa-onnx AAR does not ship it). Clean/rebuild so `jniLibs` refresh; see `prebuilt-download.gradle`. |
| Core ML `hasAccelerator` false on Simulator | The Simulator has no Neural Engine; Core ML runs on the Mac's CPU/GPU there and does not predict device behaviour — test on a physical device |
| A create call rejects with `<MODULE>_PROVIDER_FAILED` (`phase: 'init'`) | Read `error.userInfo.attempts` (`reason`, `message`) and the `SherpaOnnx:ort` log line; add `'cpu'` to the list to fall back |
| `engine.executionProvider` is `'cpu'` although `'coreml'` was listed first | The Core ML attempt did not create the engine; see `engine.providerAttempts` |
| QNN models crash | Re-export the QNN context binary for the exact SoC family; mismatched HTP versions crash |

**Unsupported hardware:**
- RK35xx (Rockchip) — no QNN/NNAPI acceleration
- Ascend NPU — not supported by ONNX Runtime mobile

**Performance tips:**

- QNN runs only on supported Qualcomm devices with context binaries built for that SoC family
- NNAPI and XNNPACK may not accelerate all ops — the runtime falls back to CPU per-op
- Core ML: every init converts and compiles the model unless the `coreml:<file>` sets a `ModelCacheDirectory`; measure init and run time per model on the target devices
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

