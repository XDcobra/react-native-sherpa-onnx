# Memory and models

> For a short summary see [Built for Low-End & Real-World Mobile Devices](../README.md#built-for-low-end--real-world-mobile-devices) in the root README.

This guide helps you plan model selection, estimate peak RAM, and avoid OOM crashes before you ship.

---

## Contents

- [Why memory matters for on-device speech](#why-memory-matters-for-on-device-speech)
- [How much RAM does a model need?](#how-much-ram-does-a-model-need)
- [Offline vs streaming: memory profile differences](#offline-vs-streaming-memory-profile-differences)
- [Running multiple engines concurrently](#running-multiple-engines-concurrently)
- [Buffer memory](#buffer-memory)
- [Segmentation engine, offline-only models, and OOM mitigation](#segmentation-engine-offline-only-models-and-oom-mitigation)
- [Segment links metadata](#segment-links-metadata)
- [Platform limits and OOM signals](#platform-limits-and-oom-signals)
  - [Out-of-memory error codes](#out-of-memory-error-codes)
  - [Testing out-of-memory handling](#testing-out-of-memory-handling)
- [Practical checklist](#practical-checklist)

---

## Why memory matters for on-device speech

ONNX models are loaded fully into native (C++) memory and held resident for the lifetime of the engine handle. Unlike a web API call, **every active engine costs RAM all the time**—not only during inference. On constrained mobile hardware (2–4 GB total, often 1–1.5 GB available to an RN app), a single large model can represent 20–50 % of your budget.

Key consequences:

- Loading a second or third engine (e.g. STT + TTS + enhancement) multiplies the base cost.
- Streaming engines are resident for longer than offline engines (they are long-lived handles vs. one-shot jobs).
- Large model families (Whisper large, Kokoro) cost more than compact alternatives (Zipformer small, VITS).

---

## How much RAM does a model need?

There is no single answer—it depends on the model family, quantization, and how the native runtime maps weights. Use the table below as **rough** planning figures based on typical sherpa-onnx ONNX model sizes:

| Feature | Small / quantized (int8) | Medium | Large |
|---------|--------------------------|--------|-------|
| STT – Zipformer transducer | ~60–120 MB | ~150–250 MB | — |
| STT – Paraformer | ~100 MB | ~200 MB | — |
| STT – Whisper | ~200 MB (tiny) | ~400 MB (base) | ~1.5 GB (large) |
| STT – SenseVoice | ~130 MB | — | — |
| TTS – VITS | ~40–80 MB | ~120 MB | — |
| TTS – Matcha | ~80–160 MB | — | — |
| TTS – Kokoro | ~300 MB | — | — |
| TTS – Zipvoice | ~200 MB | — | — |
| VAD (Silero) | ~5 MB | — | — |
| Speech enhancement (GTCRN) | ~5 MB | — | — |
| Alignment (wav2vec2), per engine | ~350 MB | — | — |
| Punctuation | ~50–100 MB | — | — |

> **Important:** these are weight-file sizes. Peak RSS during inference may be 1.2–1.5× higher due to activation tensors, especially for encoder-decoder models (Whisper, Matcha, Kokoro). Int8/quantized models reduce weight size by ~50–70 % and the SDK supports them via `quantization: 'int8'` (or `'fp16'`, `'int4'`, etc.).

**Recommendation:** prefer quantized (int8) models. Select this via `quantization: 'int8'` in `SttInitializeOptions` / `TtsInitializeOptions` / other feature options.

---

## Offline vs streaming: memory profile differences

| Aspect | Offline (batch) | Streaming (live) |
|--------|----------------|-----------------|
| Engine lifetime | Short — created, used, released | Long — held open for session |
| Audio buffer in RAM | One full buffer before processing | Chunked; only current window |
| Text buffer in RAM | Entire output until released | Appended segments; ring-evictable |
| Peak RAM | Spike during inference, zero after release | Constant base cost while active |
| Multiple concurrent | Rare (sequential jobs typical) | Common (STT → TTS pipeline) |

**Offline engines** should be released promptly with `engine.destroy()` after the job completes. This includes the alignment engine: it owns its wav2vec2 model from `createAlignment({ model })` until `destroy()`, and `destroy()` frees that model and its working memory (nothing is kept process-wide). Keep the handle in React state only as long as the UI needs the engine; release in a `useEffect` cleanup.

**Streaming engines** are designed to stay open (e.g., for a microphone session). Budget their RAM as a fixed cost for the feature lifetime.

---

## Running multiple engines concurrently

Each active engine holds its model weights in native memory independently. Running STT + TTS + enhancement simultaneously:

```
~120 MB  (Zipformer STT, int8)
+ ~80 MB  (VITS TTS, int8)
+  ~5 MB  (GTCRN enhancement)
= ~205 MB base model cost (+ inference activation overhead)
```

**Guidelines:**
- Do not load more engines than your UX needs simultaneously. Lazy-load and release eagerly.
- If pipeline stages are sequential (e.g., transcribe file → generate speech), release the first engine before creating the second whenever latency allows.
- Use `detectSttModel()` / `detectTtsModel()` (or unified [`detectModel`](model-detect.md) for category-unknown folders) before `createStt()` / `createTts()` — detection is stateless and does not load model weights. See [model-detect.md](model-detect.md).
- On low-memory devices (< 3 GB) avoid Whisper base/large, Kokoro, and Zipvoice simultaneously with other engines.

---

## Buffer memory

Buffers accumulate audio or text data in native memory.

| Buffer type | Memory grows when | Release trigger |
|------------|-------------------|-----------------|
| `OfflineAudioBuffer` | PCM samples are appended | `releasePipelineAudioBuffer()` |
| `OfflineTextBuffer` | Text segments are written | `releasePipelineTextBuffer()` |
| `LiveAudioBuffer` (streaming) | Upstream writes faster than downstream reads | Bounded by ring capacity |
| `LiveTextBuffer` (streaming) | Upstream writes faster than downstream reads | Bounded by ring capacity |
| `OfflineSegmentBuffer` | Segments are linked | `releasePipelineSegmentBuffer()` |
| `LiveSegmentBuffer` (streaming) | Segments are linked | Evicted per ring policy |

For large audio files (> 10 minutes, > 50 MB PCM), use `createOfflineAudioBufferFromFile()` with a `FileSource` instead of appending chunks — the native layer can avoid a full in-memory copy when the source is a file path.

See also: [audiobuffer-offline.md](./audiobuffer-offline.md), [audiobuffer-streaming.md](./audiobuffer-streaming.md), [textbuffer-offline.md](./textbuffer-offline.md), [textbuffer-streaming.md](./textbuffer-streaming.md).

---

## Segmentation engine, offline-only models, and OOM mitigation

Many sherpa-onnx model bundles are **offline-only**: there is often **no streaming** variant with comparable quality, so apps naturally gravitate toward **offline engines** (`createStt`, `createTts`, batch enhancement, etc.). Offline inference usually works on **larger windows** of audio or text at once. Holding long recordings or big buffers in memory while the engine runs can push **peak RSS** high—especially on **low-memory devices**—and leads to **OOM** crashes that streaming-only mitigation cannot solve (because the model simply does not support online inference).

The SDK **segmentation engine** is introduced partly to **counter that OOM pressure**. Instead of one monolithic offline pass over an entire file or session, you **split** the workload into **smaller segments** (time- or policy-driven chunks) and run the **same offline model** on each chunk sequentially or as orchestrated by the pipeline. Peak memory then tracks **segment size** and active buffers much more than **total duration**, which makes **offline models practical on constrained hardware**.

**Tradeoff:** segment boundaries can **slightly reduce quality** versus a single full-buffer offline run (less global context, effects at cuts). For many products this is preferable to **crashes** or **refusing** long inputs.

Full API and modes: [segmentation-engine.md](./segmentation-engine.md). Feature-specific integration (STT, TTS, enhancement, punctuation, separation, …) is documented in each feature’s **`## Segmentation`** section.

---

## Segment links metadata

`SegmentLink` and `SegmentLinkMap` are lightweight metadata structures (a few kilobytes even for long sessions). They do not duplicate audio or text payload bytes. For pure RAM accounting, link overhead is negligible compared with models and PCM/text buffers.

---

## Platform limits and OOM signals

### iOS

- The OS sends memory-pressure notifications; the app is killed if it exceeds a per-device threshold (no fixed number, varies from ~1 GB on older devices to > 2 GB on newer ones). Subscribe with `onMemoryPressure` from `react-native-sherpa-onnx/memory` to react to them — see [memory-pressure.md](memory-pressure.md).
- A catchable C++ allocation failure (`std::bad_alloc`) on an offline run or on a model init rejects with **`<MODULE>_OUT_OF_MEMORY`** (see [Out-of-memory error codes](#out-of-memory-error-codes)). OS process kills and hard native aborts still terminate without a JS error — watch for silent crashes in logs.
- A JS reload (the module is invalidated) removes every engine of the process-wide engine registry of a module, with a bounded wait for the runs that still use one: the reloaded JS context cannot reach the old instance ids, so engines left behind would only keep their models in memory. An init that is still loading when this happens releases what it loaded.
- Recommendation: test on the lowest-tier device you intend to support.

### Android

- The JVM + native heap share a per-process limit. Large models loaded via JNI count against native heap.
- JVM `OutOfMemoryError` and a catchable native `std::bad_alloc` on an offline run or on a model init surface as **`<MODULE>_OUT_OF_MEMORY`** (see [Out-of-memory error codes](#out-of-memory-error-codes)). That does not cover the OS low-memory killer or hard aborts inside ONNX Runtime / sherpa-onnx.
- The OS reports memory pressure through `onTrimMemory` / `onLowMemory`; `onMemoryPressure` delivers these to JS (see [memory-pressure.md](memory-pressure.md)). Test with `adb shell am send-trim-memory <package> RUNNING_CRITICAL`.
- Use `adb shell dumpsys meminfo <package>` during testing to monitor native heap usage.
- Devices with ≤ 2 GB RAM should use only small/int8 models and a single engine at a time.
- **Video decoders and trim signals:** the video buffer drops idle decoders and decode sessions when the system reports memory pressure through `onTrimMemory`. Up to Android 13 the level `TRIM_MEMORY_COMPLETE` (80) and `onLowMemory` count as critical. Since Android 14 (API 34) the system sends only `TRIM_MEMORY_UI_HIDDEN` (20) and `TRIM_MEMORY_BACKGROUND` (40) and no longer calls `onLowMemory`, so on API 34 and newer `TRIM_MEMORY_BACKGROUND` (the app went to the background) counts as critical; `UI_HIDDEN` stays moderate on every version.

### Out-of-memory error codes

A failed allocation inside the engine rejects with the module's code, on every offline run and on every model init. The error message keeps the native text. Retry with smaller parts (see the [segmentation engine](segmentation-engine.md)) or a smaller model.

At model init, sherpa-onnx catches allocation failures inside its create functions and only returns no engine. The SDK still sees them when the allocation went through C++ `operator new`: it records such a failure on the creating thread and reports the attempt as out of memory. An allocation that bypasses `operator new` (for example ONNX Runtime's arena, which uses `malloc`) is not seen; that attempt is an ordinary failed create (`create_failed`) and the attempt list moves on. Its error text says the native create returned null and lists the possible causes (invalid model or config, execution provider failure, out of memory), because sherpa-onnx only logs the reason. Online punctuation catches the same way at run time; a null result there rejects with `PUNCTUATION_OUT_OF_MEMORY` when the failure went through `operator new`, otherwise with `PUNCTUATION_FAILED` (or `PUNCTUATION_PROVIDER_FAILED` on an accelerated provider).

| Module | Code |
|--------|------|
| Speech-to-text | `STT_OUT_OF_MEMORY` |
| Text-to-speech | `TTS_OUT_OF_MEMORY` |
| Speech enhancement | `ENHANCEMENT_OUT_OF_MEMORY` |
| Source separation | `SEPARATION_OUT_OF_MEMORY` |
| Audio tagging | `AUDIO_TAGGING_OUT_OF_MEMORY` |
| Language identification | `LANGUAGE_ID_OUT_OF_MEMORY` |
| Punctuation | `PUNCTUATION_OUT_OF_MEMORY` |
| Speaker embedding / identification | `SPEAKER_EMBEDDING_OUT_OF_MEMORY` |
| Alignment | `ALIGNMENT_OUT_OF_MEMORY` (from `createAlignment` when the model does not fit, or from a call) |
| Diarization | `DIARIZATION_OUT_OF_MEMORY` |
| Voice activity detection | `VAD_OUT_OF_MEMORY` (also from a segmentation policy with a VAD model) |
| Keyword spotting | `KWS_OUT_OF_MEMORY` |
| Text recognition (OCR) | `OCR_OUT_OF_MEMORY` (model init) |

An out-of-memory failure at init ends the provider list: no later entry is tried, because the next attempt would need the same memory. Every other init failure is `<MODULE>_PROVIDER_FAILED` (the last attempt was not `cpu`) or `<MODULE>_INIT_FAILED` (it was), see [execution-providers.md](execution-providers.md#errors-module_provider_failed). An accelerator's own memory error is not process memory: it is an ordinary failed attempt and the list goes on.

### Testing out-of-memory handling

> **Debug builds only.** The fault injection below is compiled only into debug native builds (Android: CMake build type Debug, no `NDEBUG`; iOS: Debug configuration, `DEBUG` defined). Release binaries do not contain it.

To prove the whole chain (native guard, bridge, Kotlin or Objective-C, JS error code) without a real allocation failure, a debug build throws `std::bad_alloc` at the start of a guarded native call. The switch is read at every call, so it can change without restarting the app.

- Android: system property `debug.sherpaonnx.inject_oom`, for example `adb shell setprop debug.sherpaonnx.inject_oom enhancement:run` (clear with `adb shell setprop debug.sherpaonnx.inject_oom ""`).
- iOS: environment variable `SHERPA_ONNX_INJECT_OOM` (Xcode scheme, or `SIMCTL_CHILD_SHERPA_ONNX_INJECT_OOM=... xcrun simctl launch ...`).

The value is a comma-separated list of `<module>[:run|:init]` entries; without a suffix the phase is `run`. Modules: `stt`, `tts`, `enhancement`, `separation`, `audio_tagging`, `language_id`, `punctuation`, `speaker_embedding`, `alignment`, `diarization`, `vad`, `kws`, `ocr`, or `all`. A fired injection logs one line (`debug OOM injection fired: module=... phase=...`).

At runtime on both platforms (the iOS variable cannot change after launch), use `setDebugOomInjection` from `react-native-sherpa-onnx/diagnostics` ([native-diagnostics.md](./native-diagnostics.md)). Its override is checked first; the property / variable apply while no override is set. In a release build it does nothing and resolves `false`.

### General signals

| Signal | Likely cause |
|--------|-------------|
| Silent app crash on model load / long offline job | Model or activation tensors too large for available native heap (OS kill; not always `<MODULE>_OUT_OF_MEMORY`) |
| Promise reject `<MODULE>_OUT_OF_MEMORY` | Catchable JVM/native allocation failure on a guarded offline path |
| `Error: cannot allocate buffer` from native | Audio buffer size exceeds OS limit |
| JS bridge timeout during inference | Long ONNX inference blocking native thread (consider streaming) |
| Partial results missing | LiveBuffer eviction racing with consumer |

---

## Practical checklist

Before releasing your app with on-device speech:

- [ ] **Measure on device** — use Xcode Instruments (iOS) or Android Studio Memory Profiler with your actual model set.
- [ ] **Test the smallest device** you intend to ship on; OOM only shows up under real constraints.
- [ ] **Release engines promptly** — call `engine.destroy()` as soon as a session or job is done.
- [ ] **Release buffers promptly** — call the corresponding `release*` function after reading results.
- [ ] **Prefer int8 quantized models** — set `quantization: 'int8'` when initializing, or leave `modelType: 'auto'` (default).
- [ ] **Avoid simultaneous large models** — Whisper large + Kokoro + alignment on an older device will OOM.
- [ ] **Use file-based input** for large audio files — avoids double-buffering PCM in RAM.
- [ ] **Stream when possible** for long sessions — streaming audio/text buffers are ring-bounded; offline buffers are unbounded.
- [ ] **If you must use offline-only models on low RAM**, plan **segmentation** (smaller chunks + offline engine per chunk) — see [Segmentation engine, offline-only models, and OOM mitigation](#segmentation-engine-offline-only-models-and-oom-mitigation) and [segmentation-engine.md](./segmentation-engine.md).

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.

