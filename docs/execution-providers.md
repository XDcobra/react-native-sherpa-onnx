# Execution Providers

Hardware acceleration for ONNX Runtime: Core ML (iOS), NNAPI and XNNPACK (Android), XNNPACK (iOS, where the build has it) and QNN (Qualcomm NPU: the speech recognizers run QNN context-binary packs; device and runtime probes). The SDK gives you the tools: a provider request for every engine, a report of what was tried, typed errors and device probes. Which provider is worth using for which model is your app's decision.

**Import path:** `react-native-sherpa-onnx/provider`. For a one-shot native init smoke test, use `testSherpaInit` from `react-native-sherpa-onnx`.

---

## Table of Contents

- [Overview](#overview)
- [Quick start](#quick-start)
- [API reference](#api-reference)
  - [ProviderRequest](#providerrequest)
  - [engine.executionProvider and engine.providerAttempts](#engineexecutionprovider-and-engineproviderattempts)
  - [Attempts and the pre-check](#attempts-and-the-pre-check)
  - [Errors: `<MODULE>_PROVIDER_FAILED`](#errors-module_provider_failed)
  - [Options files](#options-files)
  - [getCoreMlSupport()](#getcoremlsupportmodelbase64-provider)
  - [getNnapiSupport()](#getnnapisupportmodelbase64-provider)
  - [getXnnpackSupport()](#getxnnpacksupportmodelbase64-provider)
  - [getQnnSupport()](#getqnnsupportmodelbase64-provider)
  - [getQnnDeviceInfo()](#getqnndeviceinfo)
  - [prepareQnnRuntime()](#prepareqnnruntimeoptions)
  - [probeQnnRuntime()](#probeqnnruntime)
  - [getAvailableProviders()](#getavailableproviders)
  - [AccelerationSupport](#accelerationsupport)
- [Limits](#limits)
- [QNN status and runtime libraries](#qnn-status-and-runtime-libraries)
- [Running a QNN pack](#running-a-qnn-pack)
- [Detailed Examples](#detailed-examples)
- [Troubleshooting](#troubleshooting)
- [Contributor notes](#contributor-notes)
- [See Also](#see-also)

---

## Overview

| Provider | Platform | Engines and the SDK's own sessions | Probe |
| --- | --- | --- | --- |
| `cpu` | all | always | |
| `coreml` | iOS 15.1+ | yes | `getCoreMlSupport` |
| `nnapi` | Android API 27+ | yes | `getNnapiSupport` |
| `xnnpack` | Android and iOS, wherever the ONNX Runtime build lists it | yes | `getXnnpackSupport` |
| `qnn` | Android, Qualcomm Snapdragon with a Hexagon HTP | the speech recognizers (offline and streaming) of the model types with a QNN path, with a QNN context-binary pack of the device's SoC and the QNN runtime your app ships; the pre-check decides from the pack's files and the device before anything is loaded (`model_mismatch`, `runtime_missing`). `unavailable` / `not_compiled` in the other engines and in the SDK's own sessions. See [Running a QNN pack](#running-a-qnn-pack) | `getQnnSupport` (probes ONNX Runtime's QNN EP; its `hasAccelerator` is the [runtime probe](#probeqnnruntime)) |

```mermaid
flowchart LR
  R["provider: string or list"] --> A1["attempt 1"]
  A1 -- created --> E["engine: executionProvider, providerAttempts"]
  A1 -- unavailable or failed --> A2["attempt 2 ..."]
  A2 -- created --> E
  A2 -- all failed --> X["PROVIDER_FAILED or INIT_FAILED"]
  A1 -- out of memory --> M["OUT_OF_MEMORY, the list ends"]
```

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

An accelerator can change the speed and the output of a model, and both depend on the model, the OS version and the device. Validate your own models on the target devices before you enable a provider (see [Limits](#limits)).

---

## API reference

### `ProviderRequest`

```ts
type ProviderRequest = string | readonly string[]; // default 'cpu'
```

```ts
const tts = await createTts({ modelSource, provider: ['coreml', 'cpu'] });
```

The `provider` option of every `create*` function (STT, streaming STT, TTS, VAD, KWS, speaker embedding, audio tagging, punctuation, language ID, enhancement, separation, diarization, OCR), of the alignment model (`createAlignment({ model: { provider } })`) and of the VAD of a segmentation policy. It is strict:

- A **string** is exactly one attempt. If it cannot create the engine, the create call rejects.
- A **list** is tried in order. The first attempt that creates the engine wins; later entries are not tried.
- **Nothing is added.** No `cpu` follows a string or the end of a list, plain `'coreml'` is ONNX Runtime's default on every iOS version, and a name no engine knows is an unavailable attempt, never `cpu`. To fall back to cpu, put `'cpu'` last.

An entry is `'cpu'`, `'xnnpack'`, `'nnapi'`, `'coreml'`, `'qnn'` or `'<name>:<options file>'` (see [Options files](#options-files)). An empty string, an empty list, a non-string entry or an entry with a line break rejects with `PROVIDER_INVALID_REQUEST` before any native call. In an options entry, a `file://` URI is turned into the plain path (`coreml:file:///data/x.cfg` is `coreml:/data/x.cfg`, percent-escapes are decoded); a URI whose path decodes to a control character (`%0A`, `%00`) rejects with `PROVIDER_INVALID_REQUEST` (natively: the attempt is `options_rejected`), so one entry is always one attempt; any other path must be absolute.

---

### `engine.executionProvider` and `engine.providerAttempts`

```ts
interface ProviderAttempt {
  provider: string;                 // as passed, including ':<file>'
  outcome: 'created' | 'unavailable' | 'failed';
  reason?: 'unknown_provider' | 'platform' | 'not_compiled' | 'runtime_missing' | 'os_version'
         | 'options_rejected' | 'model_mismatch' | 'create_failed' | 'out_of_memory';
  message?: string;                 // one line, at most 400 characters
  durationMs: number;               // time spent on this attempt
  model?: string;                   // engines of several models only
}
readonly executionProvider: ExecutionProvider;       // bare name: 'cpu' | 'coreml' | 'xnnpack' | 'nnapi' | 'qnn'
readonly providerAttempts: readonly ProviderAttempt[];
```

```ts
engine.executionProvider; // 'coreml', or 'cpu' when the Core ML attempt did not create the engine
engine.providerAttempts;  // [{ provider: 'coreml', outcome: 'failed', reason: 'create_failed', ... }, { provider: 'cpu', outcome: 'created', ... }]
```

Every engine reports the provider that runs and every attempt, in the order they were tried. An alignment engine reports them when it has a model; without one `executionProvider` is absent and `providerAttempts` is empty. Use it to log, to remember a failed provider for a model and device, or to tell the user why an accelerator is not in use.

- `providerAttempts` of a created engine always has at least one entry: the attempt that created it. An engine that shares a model already created (the speaker embedding model is shared per model, provider and thread count) reports the attempts of the call that created it. An alignment engine owns its model and reports the attempts of its own `createAlignment` (an alignment engine without a model has none).
- `userInfo.attempts` of a rejected create is always an array, on both platforms. It is empty when the call failed before the first attempt: model detection, unreadable model files or an invalid configuration. A create that failed for another reason than the model, e.g. an invalid `provider` request, is `PROVIDER_INVALID_REQUEST` and has no `userInfo`.
- `model` names the model of an attempt for an engine of several models. Offline diarization tries the request for each model and lists the segmentation attempts, then the embedding attempts (`model: 'segmentation'`, `'embedding'`); its `executionProvider` is the first model's created provider other than `cpu`, else `cpu`.
- `executionProvider` does not say how much of the model runs there: ONNX Runtime runs every node a provider does not take on cpu without an error. The SDK's own sessions (OCR, alignment, pyannote, Sortformer) log where their nodes run (`CoreML <session>: ... partitions=P nodes=M of N`, tag `SherpaOnnx:ort`). For the other engines, `LogSeverityLevel=1` in the entry's options file makes ONNX Runtime log its own summary. Placement is a log only, not part of the API.

---

### Attempts and the pre-check

Before an attempt is built, the SDK checks it, and an attempt that cannot work here is reported without building anything. Then the engine is built; if that throws or returns nothing the attempt is `failed` / `create_failed`.

| Check | Outcome |
| --- | --- |
| No engine knows the name | `unavailable` / `unknown_provider` |
| The provider is not for this platform (Core ML on Android; NNAPI and QNN on iOS) | `unavailable` / `platform` |
| The OS is too old (NNAPI below Android API 27, Core ML below iOS 15.1) | `unavailable` / `os_version` |
| ONNX Runtime does not list the provider. `qnn`: the engine has no QNN implementation (the SDK's own sessions have none) | `unavailable` / `not_compiled` |
| The model files cannot run on this provider here, read from the files: QNN context binaries with any provider but `qnn`; `qnn` with ONNX files; QNN context binaries for another SoC than the device's, on a device without a Qualcomm SoC of the SDK's table, or whose SoC cannot be verified | `unavailable` / `model_mismatch` |
| `qnn` on a device whose SoC could run the pack, but `libQnnSystem.so` or `libQnnHtp.so` is not in the app (or not usable) | `unavailable` / `runtime_missing` |
| The options file cannot be read or its path is empty (`'cpu:'` included), ONNX Runtime rejects its keys, `MLComputeUnits=CPUAndNeuralEngine` on iOS below 16, or a `qnn:<file>` of a speech recognizer has a key other than `htp_perf_mode` or a value other than `0`, `1`, `true`, `false` | `failed` / `options_rejected` |
| The build threw or produced nothing | `failed` / `create_failed` |
| The process ran out of memory | `failed` / `out_of_memory`; ends the list (`<MODULE>_OUT_OF_MEMORY`) |

```mermaid
flowchart TD
  P[entry] --> C{pre-check}
  C -- not for this platform, OS too old,<br/>not compiled, unknown --> U[unavailable]
  C -- options file or keys rejected --> O[failed: options_rejected]
  C -- ok --> B{build the engine}
  B -- created --> OK[created]
  B -- throws or null --> F[failed: create_failed]
  B -- process out of memory --> M[failed: out_of_memory, the list ends]
```

Unknown host facts fail open: when the SDK cannot read the OS version or the ONNX Runtime provider list, the checks that need it are skipped (and logged once), so a provider is never reported unavailable from facts that were not read. The attempt is built and fails there if it cannot work.

An allocation failure that sherpa-onnx catches inside its create function is still seen when it went through C++ `operator new`; one that bypasses it (ONNX Runtime's arena uses `malloc`) stays `create_failed` (see [memory-and-models.md](memory-and-models.md#out-of-memory-error-codes)). An accelerator's own "out of memory" (device memory) is not process memory: it is an ordinary failed attempt and the list moves on.

Nothing is kept across creates. Init runs no inference, so a create call does not cover a model that builds and then fails or hangs on real input, a model that runs but gives a different result than on cpu, or a failure that aborts the process (see [Limits](#limits)).

---

### Errors: `<MODULE>_PROVIDER_FAILED`

```ts
try {
  tts = await createTts({ modelSource, provider: ['coreml'] });
} catch (e: any) {
  if (e.code === 'TTS_PROVIDER_FAILED' && e.userInfo?.phase === 'init') {
    tts = await createTts({ modelSource, provider: 'cpu' });
  }
}
```

```mermaid
flowchart LR
  subgraph init [phase init: the create call]
    I1[every attempt failed] -->|last attempt not cpu| PF1[PROVIDER_FAILED]
    I1 -->|last attempt cpu| IF[INIT_FAILED]
    I1 -->|process out of memory| OOM[OUT_OF_MEMORY]
  end
  subgraph run [phase run: after the engine exists]
    R1[a run fails] -->|engine created off cpu| PF2[PROVIDER_FAILED]
    R1 -->|on cpu| MC[the module's own code]
  end
```

`<MODULE>_PROVIDER_FAILED` has `error.userInfo = { provider, phase, attempts? }`:

| `phase` | When | `userInfo` |
| --- | --- | --- |
| `'init'` | The create call: every attempt failed or was unavailable and the last one was not `cpu`. | `provider` is the last attempt, `attempts` lists all of them. |
| `'run'` | A run failed while the engine was created with a provider other than cpu. The message ends with `(execution provider <name>)`. | `provider` names it. |

```ts
// A run that fails under the accelerator: re-create the engine on cpu.
try {
  await tts.synthesize(textIn, audioOut);
} catch (e: any) {
  if (e.code === 'TTS_PROVIDER_FAILED') {
    await tts.destroy();
    tts = await createTts({ modelSource, provider: 'cpu' });
  }
}
```

Only a failure of the engine run itself maps to `PROVIDER_FAILED`. The same failure on cpu keeps the module's usual code (`STT_TRANSCRIBE_FAILED`, `TTS_GENERATE_FAILED`, ...), and so do, on every provider, a call after `destroy()`, invalid input and a missing buffer or instance. Out of memory (the process, a typed `std::bad_alloc` or an allocation-failure text) keeps its `<MODULE>_OUT_OF_MEMORY` code on every provider and phase. In segment-based live pipelines (live-offline STT, TTS, enhancement, language ID, ...) a run that fails under a provider other than cpu stops the pipeline at once: it completes with `<MODULE>_PROVIDER_FAILED` and `userInfo` `{ provider, phase: 'run' }`, instead of running the later segments on the same provider.

**Error codes per module**

| Module | `INIT_FAILED` | `PROVIDER_FAILED` | `OUT_OF_MEMORY` |
| --- | --- | --- | --- |
| Speech-to-text (offline, streaming) | `STT_INIT_FAILED` | `STT_PROVIDER_FAILED` | `STT_OUT_OF_MEMORY` |
| Text-to-speech | `TTS_INIT_FAILED` | `TTS_PROVIDER_FAILED` | `TTS_OUT_OF_MEMORY` |
| Voice activity detection | `VAD_INIT_FAILED` | `VAD_PROVIDER_FAILED` | `VAD_OUT_OF_MEMORY` |
| Segmentation policy with a VAD model | `SEGMENTATION_POLICY_MODEL_UNAVAILABLE` (last attempt cpu, or no attempt made) | `VAD_PROVIDER_FAILED` | `VAD_OUT_OF_MEMORY` |
| Keyword spotting | `KWS_INIT_FAILED` | `KWS_PROVIDER_FAILED` | `KWS_OUT_OF_MEMORY` |
| Speaker embedding and identification | `SPEAKER_EMBEDDING_INIT_FAILED` | `SPEAKER_EMBEDDING_PROVIDER_FAILED` | `SPEAKER_EMBEDDING_OUT_OF_MEMORY` |
| Audio tagging | `AUDIO_TAGGING_INIT_FAILED` | `AUDIO_TAGGING_PROVIDER_FAILED` | `AUDIO_TAGGING_OUT_OF_MEMORY` |
| Punctuation | `PUNCTUATION_INIT_FAILED` | `PUNCTUATION_PROVIDER_FAILED` | `PUNCTUATION_OUT_OF_MEMORY` |
| Language identification | `LANGUAGE_ID_INIT_FAILED` | `LANGUAGE_ID_PROVIDER_FAILED` | `LANGUAGE_ID_OUT_OF_MEMORY` |
| Speech enhancement | `ENHANCEMENT_INIT_FAILED` | `ENHANCEMENT_PROVIDER_FAILED` | `ENHANCEMENT_OUT_OF_MEMORY` |
| Source separation | `SEPARATION_INIT_FAILED` | `SEPARATION_PROVIDER_FAILED` | `SEPARATION_OUT_OF_MEMORY` |
| Diarization (offline, streaming) | `DIARIZATION_INIT_FAILED` | `DIARIZATION_PROVIDER_FAILED` | `DIARIZATION_OUT_OF_MEMORY` |
| Text recognition (OCR) | `OCR_INIT_FAILED` | `OCR_PROVIDER_FAILED` | `OCR_OUT_OF_MEMORY` |
| Alignment (accurate) | `ALIGNMENT_INIT_FAILED` | `ALIGNMENT_PROVIDER_FAILED` | `ALIGNMENT_OUT_OF_MEMORY` |

`<MODULE>_INIT_FAILED` means the last attempt was `cpu`, or that the call failed before the first attempt: a model or configuration problem, not a provider problem. Every rejection of a create call carries `error.userInfo.attempts`, an array that is empty only when no attempt was made: `<MODULE>_INIT_FAILED`, `<MODULE>_PROVIDER_FAILED` (phase `init`, with `provider` and `phase` next to it), and `<MODULE>_OUT_OF_MEMORY`, which ends the list at the attempt that ran out of memory. Each feature's error section lists those codes. `PROVIDER_INVALID_REQUEST` is not module-prefixed: it is thrown from JS for an invalid `provider` option (see [ProviderRequest](#providerrequest)) and listed in each module's error section.

---

### Options files

```ts
await createTts({ modelSource, provider: ['coreml:/path/to/mlprogram.config', 'coreml', 'cpu'] });
```

`'<name>:<path>'` passes a file of `key=value` lines (`#` starts a comment) to the provider. One parser reads it for every provider (`coreml:`, `nnapi:`, `xnnpack:`, `qnn:`, `cpu:`). Provider keys go to the execution provider; session keys work as in sherpa-onnx. Plain `'coreml'` and the other bare names set no option: everything is ONNX Runtime's default.

| Provider | Provider keys |
| --- | --- |
| `coreml:` | `ModelFormat` (`NeuralNetwork` or `MLProgram`), `MLComputeUnits` (`ALL`, `CPUAndGPU`, `CPUOnly`, `CPUAndNeuralEngine`), `ModelCacheDirectory`, and the others of the [ONNX Runtime CoreML Execution Provider](https://onnxruntime.ai/docs/execution-providers/CoreML-ExecutionProvider.html) |
| `nnapi:` | `NNAPI_FLAG_USE_FP16`, `NNAPI_FLAG_USE_NCHW`, `NNAPI_FLAG_CPU_DISABLED`, `NNAPI_FLAG_CPU_ONLY` (values `0`, `1`, `true` or `false`, where `1` and `true` set the flag; another key, another value, or `NNAPI_FLAG_CPU_DISABLED` together with `NNAPI_FLAG_CPU_ONLY` is `options_rejected`) |
| `xnnpack:` | `intra_op_num_threads` (a number >= 0, 1 to 9 digits) is the only key; another key or value is `options_rejected`, for the SDK's own sessions and the sherpa-onnx engines alike. Add `SessionConfig.session.intra_op.allow_spinning=0` to avoid thread contention between the session's thread pool and the XNNPACK pool |
| `qnn:` | in the speech recognizers: `htp_perf_mode` only (`0`, `1`, `true`, `false`; `1` pins the HTP to its maximum clocks while the engine lives, sherpa-onnx's `QnnConfig.htp_perf_mode`); another key, a session key or another value is `options_rejected`. Not to be confused with ONNX Runtime's QNN EP option `htp_performance_mode`, which only [`getQnnSupport`](#getqnnsupportmodelbase64-provider) takes |
| `cpu:` | none; session keys only |

| Session key (any provider) | Effect |
| --- | --- |
| `LogSeverityLevel` | ONNX Runtime log level of the session; `1` (INFO) shows the partition summary |
| `GraphOptimizationLevel` | ONNX Runtime graph optimization level |
| `EnableMemPattern`, `EnableCpuMemArena` | `0` turns it off |
| `ProfilingFilePrefix` | enables ONNX Runtime profiling to this file prefix |
| `SessionConfig.<key>` | any ONNX Runtime session config entry |

```
ModelFormat=MLProgram
MLComputeUnits=CPUAndNeuralEngine
ModelCacheDirectory=/path/to/a/directory/for/this/model
LogSeverityLevel=1
```

The SDK's own ONNX Runtime sessions (OCR, alignment, pyannote, Sortformer) apply every key. The other engines run in sherpa-onnx and get the whole entry: its provider keys and its session keys apply there too. For `qnn:<file>` the speech recognizers get plain `qnn`, and the file's `htp_perf_mode` goes into the engine's QNN configuration for that attempt only.

**Compute units.** The SDK does not set `MLComputeUnits`, so ONNX Runtime's default `ALL` applies.

| `MLComputeUnits` | Compute units |
| --- | --- |
| `ALL` | CPU, GPU and Neural Engine; Core ML chooses. The default. |
| `CPUAndGPU` | CPU and GPU |
| `CPUOnly` | CPU only |
| `CPUAndNeuralEngine` | CPU and Neural Engine. Core ML has it from iOS 16: below that the attempt is `failed` / `options_rejected` (the message names the requirement). The SDK never maps it to another value; to fall back, list another entry after it, for example `['coreml:<file with CPUAndNeuralEngine>', 'coreml', 'cpu']`. |

**Compiled models.** Without `ModelCacheDirectory`, Core ML converts and compiles the model on every init. With it set, ONNX Runtime keeps the compiled model in that directory and reuses it in later inits, also across app launches. ONNX Runtime does not detect a changed model: choosing the directory, invalidating it when the model, the options or the ONNX Runtime version change, and deleting it are your job.

Use one `ModelCacheDirectory` per set of model weights. The sherpa-onnx engines load their models from memory, and for such a model ONNX Runtime keys the cached model by the graph (the names of its inputs and node outputs), not by the weights: two models of the same architecture in one directory can reuse the wrong compiled model. A model loaded from a path is keyed by that path, so a file replaced at the same path reuses the stale cache as well. ONNX Runtime also treats the cache as present as soon as its output path exists, so a process killed during the first compile can leave a broken cache; delete the directory when an init with it fails.

---

### `getCoreMlSupport(modelBase64?, provider?)`

```ts
function getCoreMlSupport(modelBase64?: string, provider?: string): Promise<AccelerationSupport>;
```

```ts
const cml = await getCoreMlSupport(); // { providerCompiled: true, hasAccelerator: true, canInit: true }
```

Checks whether this device can run a session with Core ML (iOS 15.1+; Android answers `reason: 'platform'`). `hasAccelerator` is true when the device has an Apple Neural Engine that third-party models can use (iOS 17+: Core ML's compute devices; before: the hardware model). It is always `false` on the Simulator. `canInit` is true when a session with `provider` (plain `'coreml'`: ONNX Runtime's defaults) builds, Core ML took at least one node and its output equals cpu's. Pass `'coreml:<file>'` to probe an options file, for example with ML Program.

---

### `getNnapiSupport(modelBase64?, provider?)`

```ts
function getNnapiSupport(modelBase64?: string, provider?: string): Promise<AccelerationSupport>;
```

```ts
const nn = await getNnapiSupport(undefined, 'nnapi:/path/nnapi.config'); // NNAPI_FLAG_* keys
```

Checks the Android Neural Networks API. iOS answers `reason: 'platform'`; below Android API 27, `canInit` is `false` with `reason: 'os_version'`. `hasAccelerator` comes from the NNAPI device list (API 29+) and is independent of `canInit`: a device with only the reference cpu implementation has no accelerator, and a device with one can still fail `canInit` for a model whose operators NNAPI does not take. Check `canInit` with your own model.

---

### `getXnnpackSupport(modelBase64?, provider?)`

```ts
function getXnnpackSupport(modelBase64?: string, provider?: string): Promise<AccelerationSupport>;
```

```ts
const xnn = await getXnnpackSupport(); // { providerCompiled: true, hasAccelerator: true, canInit: true }
```

Checks the XNNPACK provider, a CPU library with optimized kernels. It is available wherever the ONNX Runtime build lists `XnnpackExecutionProvider`; on a build without it `providerCompiled` is `false` and `reason` is `'not_compiled'`. `hasAccelerator` equals `providerCompiled` (there is no separate hardware). Both engine kinds (the SDK's own sessions and the sherpa-onnx engines) take only `intra_op_num_threads` from an `xnnpack:<file>`; any other provider key or value is `options_rejected`.

---

### `getQnnSupport(modelBase64?, provider?)`

```ts
function getQnnSupport(modelBase64?: string, provider?: string): Promise<AccelerationSupport>;
```

```ts
const qnn = await getQnnSupport(); // probes with the QNN context-binary test model
```

Checks QNN (Qualcomm AI Engine Direct), Android only; iOS answers `reason: 'platform'`. The device is judged first, from the same native facts as [`getQnnDeviceInfo`](#getqnndeviceinfo): a device that is no eligible Qualcomm phone answers `canInit: false`, `hasAccelerator: false` and its device reason (`soc_unknown`, `not_qualcomm` or `unsupported_soc`, the reasons of [`probeQnnRuntime`](#probeqnnruntime)), and no QNN library is loaded. It needs a Qualcomm Snapdragon device with a Hexagon HTP, the QNN runtime libraries your app ships ([status](#qnn-status-and-runtime-libraries)) and a QNN-compatible model (an `.onnx` compiled for QNN, or a QNN context binary); without `modelBase64` the probe uses a context-binary test model. `hasAccelerator` is the answer of [`probeQnnRuntime`](#probeqnnruntime) (a backend and device can be created), not a symbol lookup. The SDK's own sessions do not select QNN; sherpa-onnx engines that have a QNN implementation use their own QNN path; this probe tests ONNX Runtime's QNN EP only.

After [preparation](#prepareqnnruntimeoptions) with `libDir`, the SDK supplies the absolute `backend_path` to ONNX Runtime. A `qnn:` options file that sets `backend_type` or a different `backend_path` makes the probe fail.

---

### `getQnnDeviceInfo()`

```ts
function getQnnDeviceInfo(): Promise<QnnDeviceInfo>;
```

```ts
const info = await getQnnDeviceInfo(); // e.g. { soc: 'SM8650', htpArch: 'V75', eligible: true, reason: 'ok', ... }
```

Reads what the device reports (Android 12+: `ro.soc.manufacturer` and `ro.soc.model`, the values of `Build.SOC_MANUFACTURER` and `Build.SOC_MODEL`) and judges it. The values are read natively once and are the same facts the provider pre-check compares a QNN pack with. It reads the device only, never a file name, and it does not look for the QNN runtime libraries.

| Field | Meaning |
| --- | --- |
| `eligible` | QNN can be tried here: a Qualcomm SoC from the SDK's table (`reason: 'ok'`) |
| `reason` | `ok`, `platform` (iOS), `soc_unknown` (Android below 12, or the fields are empty), `not_qualcomm` (Unisoc, MediaTek, Samsung, Google, ...), `unsupported_soc` (a Qualcomm part outside the table: no known HTP or no model packs) |
| `soc` | normalized SoC name (`'SM8650'`; a suffix such as `-AB` is dropped), `null` unless eligible |
| `htpArch` | Hexagon generation (`'V68'` ... `'V81'`), `null` when unknown |
| `socManufacturer`, `socModel` | the raw fields |
| `androidApi` | Android API level, `null` on iOS |
| `simulated` | `true` when a [test simulation](#qnn-test-simulation) replaced the values |

Errors: `PROVIDER_QNN_DEVICE_INFO_FAILED` when the native read fails or the native side answers a reason this SDK does not know.

The SoC table is native and the only one in the SDK: the device facts, a pack's `qnn.socModel` / `htpArch` and the pre-check all use it. It follows the SoCs upstream sherpa-onnx publishes QNN model packs for; the ids are those of `Qnn_SocModel_t` in the QAIRT headers. The SDK has no manufacturer allow-list beyond Qualcomm (`QTI`, `Qualcomm`).

| SoC | HTP | SoC | HTP |
| --- | --- | --- | --- |
| SM8350 | V68 | SA8295 | V68 |
| SM8450, SM8475 | V69 | SA8255 | V73 |
| SM8550 | V73 | QCS9100 | V73 |
| SM8650 | V75 | SM8750 | V79 |
| SM8850 | V81 | | |

---

### `prepareQnnRuntime(options?)`

```ts
function prepareQnnRuntime(options?: { libDir?: string; skelDir?: string }): Promise<QnnPrepareStatus>;
```

```ts
const prep = await prepareQnnRuntime({ libDir });
if (!prep.ok) throw new Error(prep.message ?? prep.reason);
```

The SDK coordinates preparation with engine creation and device probes across threads. You can start other engines concurrently without an app-level lock. Await successful preparation before inspecting a QNN pack, calling `probeQnnRuntime` or `getQnnSupport`, or creating a recognizer that needs the selected QNN paths.

- **`libDir`** selects `libQnnHtp.so` and `libQnnSystem.so` by absolute path. Pack inspection, probes and both speech recognizers use those files. Omit it to load by name from the app's native libraries. Once a directory is selected, omitting it reuses that directory.
- **`skelDir`** tells FastRPC where to find `libQnnHtpV<nn>Skel.so`. It defaults to `libDir`. The SDK puts the Skel directory first in `ADSP_LIBRARY_PATH` and retains the app's native library directory and system entries. If you rely on the native library directory for the Skel, it must be extracted as a file (`useLegacyPackaging = true`).
- **One library set per process.** Repeating the same call is safe. Once either library loads, even during pack inspection or a partially successful prepare, switching directories rejects with `PROVIDER_INVALID_REQUEST`. The SDK compares canonical paths, so aliases that resolve to the same directory are accepted. Before either library loads, selecting another directory replaces the previous Skel entry.
- **Directories** must be absolute, exist and allow searches by the app. The app needs read access to the files. Paths containing `..` segments, semicolons, NULs or line breaks reject with `PROVIDER_INVALID_REQUEST`.
- An ineligible device returns its [device reason](#getqnndeviceinfo) without loading anything. A missing or unloadable library returns `ok: false` with `library_missing` or, if only System failed, `system_library_missing`. The SDK keeps the selected paths for retries. A failed native call rejects with `PROVIDER_QNN_RUNTIME_FAILED` and a failed device check with `PROVIDER_QNN_DEVICE_INFO_FAILED`.
- If preparation changes the selection during a probe, pack inspection or engine pre-check, the message or `binaryInfoDetail` starts with `qnn_selection_changed:`. The reason stays `library_missing` for probes and pack inspection or `runtime_missing` for engine attempts. Wait for preparation to finish and retry.

---

### `probeQnnRuntime()`

```ts
function probeQnnRuntime(): Promise<QnnRuntimeStatus>;
```

```ts
const rt = await probeQnnRuntime(); // { ok: false, reason: 'library_missing', ... } without the libraries
```

Asks the QNN runtime itself whether a Hexagon HTP backend and device can be created: the device check, then `libQnnHtp.so`, its `QnnInterface_getProviders` entry (the only symbol the library exports), the backend, and the device (this one reaches the DSP through FastRPC and needs the Skel). It frees what it creates; the library stays loaded. The SDK's own code never ends the process on a failure here: every failure is a `reason` (`library_missing`, `symbol_missing`, `no_provider`, `backend_create_failed`, `device_create_failed`, or a device reason). Call [`prepareQnnRuntime`](#prepareqnnruntimeoptions) first; a native call can also reject with `PROVIDER_QNN_RUNTIME_FAILED`, and the device check with `PROVIDER_QNN_DEVICE_INFO_FAILED` (see [`getQnnDeviceInfo`](#getqnndeviceinfo)). `buildId` is the QNN build id of the loaded runtime (record it with the pack versions you test). `getQnnSupport().hasAccelerator` is this same check.

It tests that a device can be created, not that a model pack runs: a pack for another SoC or an older QNN version still fails.

---

### QNN test simulation

```ts
import { setDebugQnnSimulation } from 'react-native-sherpa-onnx/diagnostics';
await setDebugQnnSimulation({ soc: 'SM8650', manufacturer: 'QTI', api: 34 }); // null clears
```

When you simulate `runtime`, preparation validates both directories and records the selected library paths. It skips loading the libraries and leaves `ADSP_LIBRARY_PATH` unchanged. A subsequent engine create uses the selected paths and can load real libraries. Only an actual load locks the selection. To set up the Skel path too, simulate only device facts and call `prepareQnnRuntime({ libDir })`.

Test-only, in a debuggable Android app (it resolves `false` and does nothing in release builds and on iOS). It replaces the device facts every consumer reads (`getQnnDeviceInfo` and the provider pre-check of a create call), and with `runtime` the answer of `probeQnnRuntime` and `prepareQnnRuntime` (no library is touched; the result says `simulated: true`), so the Snapdragon paths of your own code run on any phone. With the SoC of a QNN pack simulated, a create with `['qnn']` passes the pre-check and really loads the QNN runtime your app ships: on a phone without a Hexagon HTP it then ends `failed` / `create_failed`, and the process stays alive. A field you leave out keeps the real value. A bad field rejects with `DIAGNOSTICS_QNN_SIMULATION_INVALID_ARGUMENT`; `DIAGNOSTICS_QNN_SIMULATION_FAILED` is a native failure. An `api` below 31 hides the real SoC fields too, and the simulated `api` is also the API level the NNAPI pre-check reads (`os_version`) while the simulation is on. `getDebugQnnSimulation()` returns the spec in effect.

Once the device check passes, `runtime` controls the status of each call.

| `runtime` | `prepareQnnRuntime()` | `probeQnnRuntime()` |
| --- | --- | --- |
| `ok` | Succeeds | Succeeds |
| `library_missing` | Fails with `library_missing` | Fails with `library_missing` |
| `system_library_missing`, `adsp_path_failed` | Fails with the selected reason | Succeeds if called separately |
| `symbol_missing`, `no_provider`, `backend_create_failed`, `device_create_failed` | Succeeds | Fails with the selected reason |

A simulated prepare success marks the process as prepared. The context-binary metadata reader uses the real, CPU-only `libQnnSystem.so` API independently of the runtime simulation. Unknown `runtime` values reject with `DIAGNOSTICS_QNN_SIMULATION_INVALID_ARGUMENT`.

---

### `getAvailableProviders()`

```ts
function getAvailableProviders(): Promise<string[]>;
```

```ts
await getAvailableProviders(); // e.g. ['coreml', 'xnnpack', 'cpu'] on iOS
```

Lists the execution providers of the bundled ONNX Runtime. The same native code answers on both platforms, with the lower-case names the `provider` option takes: `cpu`, `xnnpack`, `nnapi`, `coreml`, `qnn`. `cpu` is always in the list. A provider this SDK does not know is listed by its ONNX Runtime name without the `ExecutionProvider` suffix, lower case. A provider in the list is compiled in; it says nothing about whether the device can use it (use the probes).

---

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

All `get*Support()` functions return this shape, answered by one native probe on both platforms. They take the same two optional parameters:

- `modelBase64`: the model whose session is probed (base64 ONNX file). Without it the SDK uses a built-in model.
- `provider`: `'<name>'` or `'<name>:<file>'`, read by the same parser as the engines. It must name the probed provider, otherwise the call rejects with `PROVIDER_INVALID_REQUEST`. An undecodable `modelBase64` rejects with `PROVIDER_<COREML|NNAPI|XNNPACK|QNN>_PROBE_FAILED`.

`reason` is set exactly when `canInit` is false: one of the pre-check reasons (`unknown_provider`, `platform`, `not_compiled`, `os_version`, `options_rejected`; QNN also `soc_unknown`, `not_qualcomm`, `unsupported_soc`, the reasons of `getQnnDeviceInfo`), then `create_failed`, `out_of_memory`, `no_nodes` (the provider took no node: every node runs on cpu), `placement_unknown` (ONNX Runtime cannot report the placement, so the probe never passes silently), `run_failed` and `output_mismatch`.

```mermaid
flowchart TD
  A[get*Support] --> B{pre-check: platform, OS version,<br/>ONNX Runtime list, options file<br/>QNN: its own shorter pre-check,<br/>the device judged before any QNN library}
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

- **Placement.** ONNX Runtime runs every node the provider cannot take on cpu without an error, so a session that builds proves nothing. The probe asks ONNX Runtime which provider took which node and requires at least one. ONNX Runtime does not list the single-node assignments of XNNPACK, and it lists the Transpose nodes that XNNPACK's layout pass inserts around convolutions and pooling as cpu nodes. For XNNPACK the probe therefore compares per operator type: the nodes of the cpu session of the same model, minus the nodes ONNX Runtime recorded under other providers, are XNNPACK's (fused convolution and quantized groups that ONNX Runtime does record under XNNPACK count as XNNPACK, inserted Transposes subtract nothing). When that cpu session cannot be built the answer is `placement_unknown`, never `no_nodes`. One limit remains: a Transpose of the model itself that the layout pass cancels counts as one node too many for XNNPACK.
- **Output.** The probe runs the model once on cpu and once on the provider with the same synthetic inputs and compares the outputs. Inputs come from the model's own metadata: dynamic dimensions are 1, floats (also half and bfloat16) follow a fixed pattern, integers and booleans are 0. Floats may differ by 1e-2 absolute plus 1e-2 relative (accelerators run in half precision), integers must be equal. A model that cannot run on cpu with synthetic inputs (a context binary, a string or sequence input, an input over four million elements, a run that fails for the probe's inputs) has no baseline: the output check is skipped and the placement check alone decides.
- **Cost.** The probe builds the model twice (cpu baseline, then the provider) and runs each once, but never holds two loaded copies: the cpu session is destroyed before the provider's is built. With the built-in model that is the provider's compile time plus a few milliseconds; with `modelBase64` it is the load time of that model, twice. The SDK does not cache probe results (Core ML compiles every time); cache the answer in your app.
- **It runs your model.** With `modelBase64` the probe runs that model on the provider. A provider that aborts the process on that model aborts the app inside `get*Support`; nothing can catch that. Keep probes of models you have not run on that provider before out of the first-launch path.
- **Size.** On Android the base64 string and the decoded model both live on the Java heap, which is small on low-memory devices. A model of tens of MB can exceed it: the call then rejects with `PROVIDER_<NAME>_PROBE_FAILED` and a Java out-of-memory message, and the app keeps running. Probe a smaller model, or none (the built-in model).

`canInit` is a device- and provider-level answer about **the probed model**. It does not say that another model, another input shape or a long run works. For an engine, `providerAttempts` and `PROVIDER_FAILED` stay the truth.

| Provider | `providerCompiled` | `hasAccelerator` | `canInit` |
| --- | --- | --- | --- |
| **Core ML** (iOS) | Core ML in the ONNX Runtime list | Neural Engine present | session builds, Core ML took a node, output matches |
| **NNAPI** (Android) | NNAPI in the list | GPU or accelerator in the NNAPI device list (API 29+) | API 27+; session builds, NNAPI took a node, output matches |
| **XNNPACK** | XNNPACK in the list | = `providerCompiled` | session builds, XNNPACK took a node, output matches |
| **QNN** (Android) | QNN in the list | the Hexagon (HTP) backend and device can be created (`probeQnnRuntime`) | session builds, QNN took a node, output matches |
| any, off its platform | `false` | `false` | `false` (`platform`) |

---

## Limits

Acceleration comes with limits no API can remove. The SDK reports what it can see; the rest is yours to validate.

- **Aborts.** A provider, or the OS framework behind it, can abort the process (no error, no JS exception) while it builds or runs a model it cannot handle, or with an option the OS version does not support. Nothing in the SDK can catch that, and neither a probe nor a create call is a guarantee. Mitigate in the app: validate each provider on the target OS versions and devices, keep untested combinations out of the first-launch path, and mark an init as in flight so that a process that dies during it is remembered as a failure of that provider.
- **Silent wrong output.** A provider can run a model without an error and produce a different result than cpu: wrong values, an empty transcript, noise. The create call does not see it and `canInit` covers only the probed model. Compare the output of the features you use on the target devices before you enable a provider for them.
- **Partial placement.** ONNX Runtime runs the nodes a provider does not take on cpu without an error. An accelerator can therefore be slower than cpu, because a model that is split into many partitions pays for the transfers between them. Measure per model.
- **Run failures.** A model can build under a provider and fail only on real input. That is `<MODULE>_PROVIDER_FAILED` with `phase: 'run'`; re-create the engine on cpu.
- **Device memory.** An accelerator's own memory error is an ordinary failed attempt, not `OUT_OF_MEMORY`.
- **`MLComputeUnits=CPUAndNeuralEngine` below iOS 16** is `options_rejected`; it is not remapped.
- **NNAPI** is deprecated by Android from API 35. The SDK still supports it, with a run-time API level check; apps decide whether to offer it.

---

## QNN status and runtime libraries

What works today, and what does not:

- **The speech recognizers run QNN packs.** Offline (`createStt`) and streaming (`createStreamingStt`) speech recognition runs QNN context-binary packs on a Snapdragon of the pack's SoC: see [Running a QNN pack](#running-a-qnn-pack). The other engines and the SDK's own sessions have no QNN path (`not_compiled`).
- **Probes.** `getQnnSupport` tests ONNX Runtime's QNN execution provider with a test model. It does not test the QNN path that the speech recognizers use.
- **Runtime preparation and an honest probe exist.** [`prepareQnnRuntime`](#prepareqnnruntimeoptions) sets up the process and [`probeQnnRuntime`](#probeqnnruntime) tells why the runtime does or does not work, without ending the process. The SDK's Android manifest declares `libcdsprpc.so` (the FastRPC library the Stub libraries link) with `required="false"`.
- **A failed QNN create does not end the process.** The SDK's sherpa-onnx build throws instead of exiting on its fatal errors and keeps a failed QNN backend or device creation, and a failed free on release, as a result; such a create ends `failed` / `create_failed` (its message adds "prepareQnnRuntime has not succeeded in this process" when that is the case).
- **The SDK ships no QNN runtime libraries.** The Qualcomm libraries (`libQnnHtp.so`, `libQnnSystem.so`, the per-generation `libQnnHtpV<nn>Stub.so` and the DSP-side `libQnnHtpV<nn>Skel.so`) are under Qualcomm's licence. The SDK neither bundles nor downloads them. The Download Manager's `Qnn` category lists model packs only, never libraries.
- **Do not download the libraries at run time.** Native code fetched after install is against the policy of common app stores. Your app ships the libraries with its own package.
- **Context-binary packs do not need `libQnnHtpPrepare.so`.** That library (about 80 MiB) is only for building graphs on the device.
- **A QNN model pack is built for one SoC.** The pre-check refuses a pack for another SoC (`model_mismatch`); a pack built with a different QNN version than the runtime you ship may still fail at create.

**Delivering the runtime as app assets**

1. Package one set per HTP generation. Use all four files from one QAIRT release, at least **2.40.0** for the speech recognizers (the version of the prebuilt's headers). The separate ONNX Runtime QNN probe uses 2.43.1 headers and can reject a runtime that works for speech.
2. Use `(await getQnnDeviceInfo()).htpArch` to select a set. Extract it to a versioned directory in private app storage, such as `noBackupFilesDir`. Keep the matching Stub next to `libQnnHtp.so` and `libQnnSystem.so`. QAIRT's HTP documentation (“Supported Library Use”) says QNN searches the directory containing `libQnnHtp.so` first for the Stub.
3. Pass that directory as `libDir`. If you extract the Skel separately, pass its directory as `skelDir`. Keep the files in place for the lifetime of the process.

## Running a QNN pack

A QNN pack (`sherpa-onnx-qnn-<SoC>-binary-...`, Download Manager category `Qnn`) holds QNN context binaries (`model.bin`, or `encoder.bin`, `predictor.bin`, `decoder.bin`, `joiner.bin`), `tokens.txt` and usually an `info.txt`. It runs only with the provider `qnn`, only on the SoC it was built for, and only with the QNN runtime your app ships.

```ts
import { prepareQnnRuntime } from 'react-native-sherpa-onnx/provider';
import { createStt } from 'react-native-sherpa-onnx/stt';

const prep = await prepareQnnRuntime({ libDir });
if (!prep.ok) throw new Error(prep.message ?? prep.reason);
const stt = await createStt({ modelSource: { kind: 'fs', path: packDir }, provider: ['qnn'] });
```

Pass `['qnn']`, not `['qnn', 'cpu']`: the files of a QNN pack cannot run on cpu, so the cpu attempt ends `model_mismatch` too (and the create rejects with `STT_INIT_FAILED` because the last attempt was cpu). The pack's CPU sibling is another model; whether to fall back to it is your app's decision.

| Model type | Context binaries (customConfig keys), in this order |
| --- | --- |
| `sense_voice`, `zipformer_ctc`, `nemo_ctc` | `qnnModel` |
| `paraformer` | `qnnEncoder`, `qnnPredictor`, `qnnDecoder` |
| `transducer`, `nemo_transducer` (offline and streaming) | `qnnEncoder`, `qnnDecoder`, `qnnJoiner` |
| `whisper`, `moonshine` | `qnnEncoder`, `qnnDecoder` |

Auto-detection and a custom init end in the same configuration: detection fills these keys from the pack's files, and a custom init takes them with `tokens` instead of the model type's ONNX keys ([STT customConfig](stt-offline.md)). Mixing them with ONNX keys rejects with `STT_INVALID_ARGUMENT`, and so does a context binary path that is not a regular file, such as a folder (sherpa-onnx would otherwise try to build one there); a path that does not exist rejects with `FILEIO_NOT_FOUND`, as for every `customConfig` file. A streaming pack is one whose `info.txt` states a chunk size; `createStreamingStt` with `modelType: 'auto'` finds its `encoder.bin`, `decoder.bin` and `joiner.bin`, and `createStt` refuses it before anything is created (`STT_MODEL_NOT_OFFLINE`, as for an ONNX streaming transducer). Its chunk size in milliseconds (from the `info.txt` next to `encoder.bin`, for auto-detected and custom paths alike) sets the session's tail padding: max(0.8 s, chunk + 20 ms).

Before downloading, use `qnnReleaseMatchesDevice(model, info)` from `react-native-sherpa-onnx/download` to compare a catalog entry's release-name hint with `getQnnDeviceInfo()`. At create time the pre-check has the final say. It verifies the files and returns `model_mismatch` when their SoC differs from the device's.

Before anything is built, the pre-check decides from the files and the device, in this order:

```mermaid
flowchart TD
  A["provider entry"] --> B{"QNN context binaries<br/>and the entry is not qnn?"}
  B -- yes --> M1["unavailable / model_mismatch"]
  B -- no --> C{"qnn: Android, engine with a QNN path,<br/>htp_perf_mode the only key?"}
  C -- no --> R["platform / not_compiled / options_rejected"]
  C -- yes --> D{"ONNX files?"}
  D -- yes --> M2["unavailable / model_mismatch"]
  D -- no --> E{"device SoC in the SDK's table?"}
  E -- no --> M3["unavailable / model_mismatch"]
  E -- yes --> F{"libQnnSystem.so loads?"}
  F -- no --> RM["unavailable / runtime_missing"]
  F -- yes --> G{"QNN System API: the binaries'<br/>SoC equals the device's?"}
  G -- no --> M4["unavailable / model_mismatch"]
  G -- yes --> I{"libQnnHtp.so loads?"}
  I -- no --> RM2["unavailable / runtime_missing"]
  I -- yes --> H["build: created, or failed / create_failed"]
```

The SoC of the binaries comes from the QNN System API (`QnnSystemContext_getBinaryInfo` of `libQnnSystem.so`) on exactly the files the engine is about to load, never from names; a binary whose binary info states no SoC is refused (`model_mismatch`, "cannot verify the SoC"). The create then rejects with the module's existing code (`STT_PROVIDER_FAILED` with `phase: 'init'`, or `STT_INIT_FAILED` when the last attempt was cpu) and `userInfo.attempts` says why.

`qnn:<file>` with `htp_perf_mode=1` pins the HTP to its maximum clocks while the engine lives (useful for latency-critical decoders; it costs power):

```
htp_perf_mode=1
```

On release (`destroy()`) sherpa-onnx frees the QNN context, device and backend; the SDK keeps both libraries loaded for the rest of the process.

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

### Read why an accelerator was not used

```typescript
const stt = await createStt({ modelSource, provider: ['nnapi', 'xnnpack', 'cpu'] });
for (const a of stt.providerAttempts) {
  console.log(a.provider, a.outcome, a.reason ?? '', a.message ?? '', `${a.durationMs} ms`);
}
```

### Is QNN worth trying on this device

```typescript
import { getQnnDeviceInfo } from 'react-native-sherpa-onnx/provider';

const info = await getQnnDeviceInfo();
console.log(info.eligible ? `Snapdragon ${info.soc} (HTP ${info.htpArch})` : `no QNN: ${info.reason}`);
```

---

## Troubleshooting

| Issue | Solution |
| --- | --- |
| A create call rejects with `<MODULE>_PROVIDER_FAILED` (`phase: 'init'`) | Read `error.userInfo.attempts` (`reason`, `message`) and the `SherpaOnnx:ort` log line; add `'cpu'` to the list to fall back |
| `engine.executionProvider` is `'cpu'` although `'coreml'` was listed first | The Core ML attempt did not create the engine; see `engine.providerAttempts` |
| `PROVIDER_INVALID_REQUEST` | Check for empty or multi-line provider entries, an empty provider list, invalid QNN directories or an attempt to switch a loaded library set. |
| An attempt is `options_rejected` | The options file cannot be read (use an absolute path or a `file://` URI), has a key the provider does not know, or `MLComputeUnits=CPUAndNeuralEngine` runs on iOS below 16 |
| `canInit` false for NNAPI | Read `reason`: `os_version` below Android API 27; `no_nodes` when the model's operators are not supported; test with `modelBase64` of your actual model |
| `canInit` false with `reason: 'no_nodes'` | The session built but the provider took no node (ONNX Runtime ran everything on cpu); the provider does not help this model |
| `canInit` false with `reason: 'output_mismatch'` | The provider's output differs from cpu's beyond half-precision tolerance; validate the model's output on that provider before you enable it |
| `probeQnnRuntime` says `library_missing` | Check that `libQnnHtp.so` matches the ABI and can load from `libDir` or the app's native libraries |
| `probeQnnRuntime` says `device_create_failed` | QNN error 1008 usually means FastRPC could not find the matching `libQnnHtpV<nn>Skel.so`. It looks in `libDir` by default. Pass `skelDir` if the Skel is elsewhere. |
| `canInit` false for QNN | The device needs a Qualcomm Snapdragon with a Hexagon HTP and the QNN runtime libraries from your own app package; the SDK ships none. `getQnnSupport` only tests ONNX Runtime's QNN EP |
| Provider not in `getAvailableProviders()` | The execution provider was not compiled into the ONNX Runtime build (the names are lower case: `xnnpack`, not `XnnpackExecutionProvider`) |
| `dlopen` / missing `OrtGetApiBase` on Android | `libonnxruntime.so` must come from the `com.xdcobra.sherpa:onnxruntime` release the SDK was built against (the sherpa-onnx AAR does not ship it). Clean and rebuild so `jniLibs` refresh; see `prebuilt-download.gradle`. |
| Core ML `hasAccelerator` false on the Simulator | The Simulator has no Neural Engine and does not predict device behaviour; test on a physical device |
| A QNN pack is refused with `model_mismatch` | The pack is for another SoC than the device's (the message names both), the device has no Qualcomm SoC of the SDK's table, the provider is not `qnn`, or the binaries do not state their SoC |
| A QNN pack is refused with `runtime_missing` | The loader could not use `libQnnSystem.so` or `libQnnHtp.so`. Check the path and loader message |
| A QNN pack ends `create_failed` | Check backend and device creation, the Skel in `libDir` (or the explicit `skelDir`), and the compatibility of the pack with your runtime. |

**Unsupported hardware:** Rockchip RK35xx has no QNN or NNAPI acceleration; Ascend NPUs are not supported by ONNX Runtime mobile.

**Performance tips:** NNAPI and XNNPACK may not accelerate all operators (the runtime keeps the rest on cpu); Core ML converts and compiles the model on every init unless `ModelCacheDirectory` is set in the options file; measure init and run time per model, because `canInit` does not guarantee a speed-up.

---

## Contributor notes

The SDK needs the sherpa-onnx prebuilts that the build scripts produce from the sherpa-onnx submodule commit and the patches of `third_party/sherpa-onnx-prebuilt/patches/`; building them locally is required and the build fails when they are missing: [internal/PREBUILT_RESOLUTION.md](internal/PREBUILT_RESOLUTION.md). The example app's `providerChecks` and `releaseChecks` run the attempt, error and probe rules of this page on a device.

## Example app

| ![Settings: QNN, NNAPI and XNNPACK support check buttons](./images/example/settings_1.png) | ![Settings: QNN and NNAPI check results with providerCompiled and canInit](./images/example/settings_2.png) | ![Settings: XNNPACK and Core ML results and the list of available providers](./images/example/settings_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Settings screen with execution provider diagnostics — left: the app and SDK version with the QNN, NNAPI and XNNPACK check buttons; middle: the QNN and NNAPI check results; right: the XNNPACK and Core ML check results and the available execution providers list.*

The monorepo example exposes **Settings** (provider diagnostics) as a developer showcase for execution-provider checks. See [example/README.md](../example/README.md#settings-and-provider-diagnostics).

---

## Types

- `QnnDeviceReason` — Reason from device eligibility checks for QNN.
- `QnnPrepareOptions` — Options passed to `prepareQnnRuntime`, including the runtime library directory.
- `QnnProbeReason` — Reason returned when probing the device or loading the QNN runtime fails.
- `QnnRuntimeReason` — Reason returned when QNN runtime preparation fails.
- `ProviderAttemptOutcome` — Whether an engine creation attempt was created, unavailable, or failed.
- `ProviderAttemptReason` — Reason recorded for an unavailable or failed provider attempt.

## See also

- [STT](stt-offline.md) — `provider` option in `createStt()`
- [TTS](tts-offline.md) — `provider` option in `createTts()`
- [OCR](ocr-offline.md) — `provider` option in `createOcr()`
- [Alignment](alignment-offline.md) — `model.provider` option of `createAlignment`
- [Segmentation engine](segmentation-engine.md) — `provider` of the VAD in a `speech_vad_model` policy
- [Diarization streaming](diarization-streaming.md) — `provider` option in `createStreamingDiarization()`
- [VAD](vad-streaming.md), [KWS](kws-streaming.md), [Punctuation](punctuation-offline.md), [Enhancement](enhancement-offline.md), [Separation](separation-offline.md), [Audio tagging](audio-tagging-offline.md), [Language ID](language-identification-offline.md), [Speaker identification](speaker-identification-offline.md), [Diarization](diarization-offline.md), [STT streaming](stt-streaming.md) — `provider` option of each engine
- [Memory and models](memory-and-models.md) — out-of-memory codes
- [Download Manager](download-manager.md) — QNN model category
- [Model Setup](model-setup.md) — Model discovery and paths

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.

## Error codes

- Import `ProviderErrorCode` as a type from `react-native-sherpa-onnx/provider` for the corresponding code strings.

| Code | Meaning |
| --- | --- |
| `PROVIDER_INVALID_REQUEST` | Invalid `provider` entry or empty list, invalid QNN directory, or a request to switch QNN library sets after loading. |
| `PROVIDER_LIST_FAILED` | Reading the available providers failed. |
| `PROVIDER_QNN_DEVICE_INFO_FAILED` | Reading the QNN device facts failed. |
| `PROVIDER_QNN_RUNTIME_FAILED` | Preparing the QNN runtime failed. |
| `PROVIDER_COREML_PROBE_FAILED` | The Core ML probe run failed. |
| `PROVIDER_NNAPI_PROBE_FAILED` | The NNAPI probe run failed. |
| `PROVIDER_QNN_PROBE_FAILED` | The QNN probe run failed. |
| `PROVIDER_XNNPACK_PROBE_FAILED` | The XNNPACK probe run failed. |
