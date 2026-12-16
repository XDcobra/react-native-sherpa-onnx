# Flutter SDK (future work)

**Status:** Open idea for a later major version (e.g. 2.0.0). No work before the 1.0 release.
**Goal:** Offer the SDK's native features to Flutter apps with the same behaviour as the React Native SDK, sharing one native core instead of maintaining two implementations.

## Why it fits

- **Data already stays native.** Apps pass buffer ids and small control calls; samples, images and text never cross the bridge. A Dart API can keep that model and call native code through `dart:ffi` without platform channels.
- **The core is shared C++.** Buffers, pipelines and the engines live in `android/src/main/cpp`, and the iOS build already compiles the same sources.
- **Differentiation.** The official `sherpa_onnx` Flutter package binds the sherpa-onnx C API. What this SDK adds (native buffer and pipeline system, PCM player, model detection and management, licences, model delivery, provider selection with fallback) has no Flutter counterpart today.

## What blocks a direct port

| Layer | Today | Needed for Flutter |
|---|---|---|
| C++ core | Shared by Android and iOS | Reused as is |
| C interface | None; JNI and Objective-C++ call C++ functions directly | A stable `extern "C"` facade over every feature for `dart:ffi` (similar in size to today's JNI glue) |
| Android platform code (Kotlin) | Tied to React Native types (`Promise`, `ReadableMap`, event emitter) | Split into a bridge-independent core plus a thin React Native adapter |
| iOS platform code (Objective-C++) | Tied to React Native in the same way | Same split |
| Public API (TypeScript) | Types, validation, docs | Rewritten in Dart |

Platform-specific parts that must move into the bridge-independent core: microphone capture, PCM playback (`AudioTrack` / `AVAudioEngine`), hardware codecs (MediaCodec / AVFoundation), downloads, Play Asset Delivery / On-Demand Resources, the Android system TTS service, QNN runtime delivery.

## Suggested order

1. **Bridge-independent native core** (also improves the React Native SDK: cleaner platform layer, testable without React Native). React Native keeps working through a thin adapter.
2. **C facade** for the core features (`extern "C"`, opaque handles, error codes as values).
3. **Pilot Flutter package** with STT, TTS, audio buffers, the PCM player and model detection.
4. Decide on full parity (OCR, video, diarization, media editing, delivery, execution providers) based on demand.

## Rough effort

- Pilot package (step 1 for the covered features, steps 2–3): several weeks.
- Full parity: several months, plus ongoing cost for a second API, its docs, tests and example app.

## Open questions

- Package layout: one repository with shared native sources, or a separate Flutter repository consuming prebuilt native libraries.
- How Dart receives native events (FFI callbacks with `NativeCallable`, or ports) for progress, segments and playback position.
- Whether the C facade becomes the documented contract for other bindings as well.
