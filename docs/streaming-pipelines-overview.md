# Streaming pipelines — shared lifecycle

This page describes what is **common** to **streaming pipeline** / live-overload handles (STT, enhancement, separation live overload, VAD, TTS live overload, punctuation, SID `labelLiveSegments`, …). Feature-specific buffer rules and ordering (e.g. when to finalize which buffer) stay on each feature’s streaming / live doc.

## Live overload vs true streaming

Two different engines can return the same **pipeline handle** surface (`stop` / `flush` / `reset` / `getStatus` / `completed`):

| Kind | What it is | Doc signal |
| --- | --- | --- |
| **True streaming** | Streaming-capable model + native online worker (`createStreamingStt`, `createStreamingEnhancement`, `createStreamingVad`, `createKws`, …) | Feature `*-streaming.md` |
| **Live overload** | **Offline** weights on **live** buffers; mandatory **segmentation** commits chunks for batch inference (“fake” streaming) | Feature `*-live.md` when the guide is **only** live overload — e.g. [speaker-identification-live.md](speaker-identification-live.md), [separation-live.md](separation-live.md), [language-identification-live.md](language-identification-live.md), [audio-tagging-live.md](audio-tagging-live.md), [tts-live.md](tts-live.md) |

Offline guides stay batch-only and **link out** to the dedicated live-overload doc (SID / Separation / SLID pattern). Do not bury live-overload API detail inside offline docs.

## Mental model

1. You create an **engine** (or reuse one) and allocate **pipeline buffers** (live audio, live text, …) as described in [audiobuffer-streaming.md](audiobuffer-streaming.md), [textbuffer-streaming.md](textbuffer-streaming.md), [segmentbuffer-streaming.md](segmentbuffer-streaming.md).
2. You call **`engine.<startMethod>(…)`** (e.g. `transcribe`, `enhance`, `process`, `punctuate`, `synthesize`). Native registers a **worker** in the streaming pipeline registry and returns a **pipeline handle** (`*PipelineHandle`).
3. Producers **append** to live buffers (mic, file ingest, another worker). The worker **drains** inputs and **writes** outputs — steady-state data stays in **native** memory; JS mostly drives lifecycle and reads slices/events.
4. You end the session with a small **control sequence** (see table below), then **`destroy()`** the engine (where applicable) and **`releasePipeline*Buffer`** on buffers.

## Pipeline handle — control surface

Note: offline alignment progress is exposed on `alignTextToAudio(..., { onProgress })` as `OrchestrationProgress`; alignment has no streaming pipeline handle progress contract.

Handles are typed per feature (`SttPipelineHandle`, `EnhancementPipelineHandle`, `SpeakerIdentificationPipelineHandle`, …) but share the same **verbs** (see `StreamingPipelineHandle` in `react-native-sherpa-onnx/audiobuffer`).

| Method / field | Role | Typical interplay |
| --- | --- | --- |
| **`completed`** | `Promise` that settles when the native worker is **done** (normal completion, `stop()`, or error). | Subscribe or `await` after you have issued **`flush()`** / **`stop()`** as required by the feature. Emits `streamingPipelineCompleted` on the native side. |
| **`stop()`** | **Hard cancel**: tear down the worker, unblock waits. | Use for user cancel or when you will release buffers immediately. After stop (or completion), the handle is **terminal**; a late `stop()` is a harmless no-op on both platforms. |
| **`flush()`** | **Soft barrier**: “drain remaining work now” — exact semantics **differ by feature** (tail audio, tail text segments, segmentation `flushFinal`, …). | Call when inputs are **logically complete** (e.g. mic stopped, live text **finalized**) so the worker can emit **final** partials/segments/chunks. **Not** a substitute for buffer `finalize*` if the feature still expects more commits. |
| **`reset()`** | Clear **internal stream state** of the model/worker where supported; may **not** stop the pipeline. | Use for “new utterance / same session” patterns when the feature documents it. |
| **`getStatus()`** | Snapshot: `isRunning`, chunk counts, `unitsRead` / `unitsWritten`, `error`, and `errorCode` (the module's code for `error`, for example `STT_OUT_OF_MEMORY`; `null` when the failure has none). | Polling, debug UI, tests. |

**`completed` rejection code:** when the worker fails, `completed` rejects with an `Error` whose `code` is the **module's own code** for that failure (for example `STT_OUT_OF_MEMORY`, `KWS_INTERNAL_ERROR`, `VAD_INTERNAL_ERROR`, `DIARIZATION_FAILED`) and whose `completion` property holds the payload. `PIPELINE_FAILED` is only the **fallback** used when native sends no code. A pipeline that cannot be **started** rejects `enhance` / `spot` / `start` with the module's start code (some modules use `PIPELINE_FAILED` there). The same code is on `getStatus().errorCode`.

**Observing `completed`:** the SDK marks `completed` as handled, so a failed pipeline whose handle nobody awaits does not raise an "unhandled promise rejection". Await it (or chain `.then`/`.catch`) when the failure matters; `getStatus()` and the `streamingPipelineCompleted` event carry the same code.

**Stop versus failure:** if a worker already failed (for example `STT_OUT_OF_MEMORY`) when `stop()` is called, `completed` rejects with that failure and its code, not with `reason: 'stopped'`. A failure that is a consequence of the stop itself, or that happens after the stop request, still completes with `reason: 'stopped'`. Same on Android and iOS.

**Calls on a finished handle:** the calls are not sent to native. `flush()` on a pipeline that ended normally or was stopped **resolves** (nothing left to flush), so the flow `flush()` → `stop()` → `await completed` works when the pipeline drained on its own first. `reset()` on such a pipeline rejects with `PIPELINE_NOT_RUNNING`. A pipeline that **failed** rejects both with that failure: the same `Error` shape as `completed` (`code` = module code such as `PUNCTUATION_OUT_OF_MEMORY`, `completion` = payload), not a "Pipeline not found" error. Native answers the same way when the call reaches it after the pipeline finished (a call that raced the completion), so the result does not depend on event timing: the rejection code is the stored `errorCode`, else the `<MODULE>_PROVIDER_FAILED` prefix of the message, else `PIPELINE_FAILED`, the same mapping as in JavaScript. `stop()` is a no-op on a finished pipeline and `getStatus()` resolves with the final state (`isRunning: false`); an id that never existed rejects with `PIPELINE_NOT_FOUND` (Android: `stop` on an unknown id is a no-op). Applies to every module that returns a pipeline handle, on Android and iOS.

**`completed` typing:** Pipeline handles expose **`Promise<StreamingPipelineCompletion>`** (see `StreamingPipelineHandle` in `react-native-sherpa-onnx/audiobuffer`).

**Ordering (rule of thumb):** finish feeding **buffers** (stop mic, **`finalizeLive*Buffer`** on inputs that define end-of-stream — for live audio, `finalizeLiveAudioBuffer` returns **`LiveAudioBufferFinishedRef`** with fresh `info`), then call **`pipeline.flush()`** so workers can process **tails**, then **`pipeline.stop()`** if you still need an explicit cancel, then **`await pipeline.completed`** when you care about the completion payload. **VAD** and **streaming enhancement** document **exceptions** (e.g. finalize already triggers terminal drain — do not double-flush blindly).

**Starting on a finalized buffer:** a streaming pipeline (STT, KWS, VAD, diarization, enhancement, punctuation, TTS live overload) must be started while its **live input and live output buffers are still recording**. A buffer that is already finalized rejects the start (`*_BUFFER_NOT_RECORDING`, for example `STT_PIPELINE_BUFFER_NOT_RECORDING`, `VAD_BUFFER_NOT_RECORDING`, `DIARIZATION_BUFFER_NOT_RECORDING`; punctuation streaming uses `TEXT_INVALID_STATE`) and nothing runs. To process a recording that is already finalized, move it into an offline buffer and use the offline API of the feature. The offline-engine live overloads (STT, punctuation, language identification, audio tagging, speaker identification, enhancement, separation) attach a segmentation engine to the live input when they start, and that attach itself fails with `SEGMENTATION_BUFFER_STATE_INVALID` on a finalized buffer. The offline STT and punctuation live overloads also check the state themselves and reject with their module's `*_INVALID_ARGUMENT` on both platforms; with `segmentation.mode: 'auto'` the attach rejects first with `SEGMENTATION_BUFFER_STATE_INVALID`. Streaming enhancement rejects a finalized input or output buffer with `ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING`.

**Punctuation streaming** documents a **stricter** post-finalize `flush()` barrier on the punctuation worker; read [punctuation-streaming.md](punctuation-streaming.md).

## Where to read next

| Topic | Doc |
| --- | --- |
| STT streaming + `SttPipelineHandle` | [stt-streaming.md](stt-streaming.md) |
| KWS streaming + `StreamingPipelineHandle` | [kws-streaming.md](kws-streaming.md) |
| TTS live overload + `TtsPipelineHandle` | [tts-live.md](tts-live.md) |
| Enhancement streaming + `EnhancementPipelineHandle` | [enhancement-streaming.md](enhancement-streaming.md) |
| Separation live overload + `SeparationPipelineHandle` | [separation-live.md](separation-live.md) |
| VAD streaming + `VadPipelineHandle` | [vad-streaming.md](vad-streaming.md) |
| Punctuation streaming + `PunctuationPipelineHandle` | [punctuation-streaming.md](punctuation-streaming.md) |
| SID live overload + `SpeakerIdentificationPipelineHandle` | [speaker-identification-live.md](speaker-identification-live.md) |
| SLID live overload + `LanguageIdPipelineHandle` | [language-identification-live.md](language-identification-live.md) |
| Audio tagging live overload + `AudioTaggingPipelineHandle` | [audio-tagging-live.md](audio-tagging-live.md) |
| Live audio as pipeline operand | [audiobuffer-streaming.md](audiobuffer-streaming.md) |
| Live text as pipeline operand | [textbuffer-streaming.md](textbuffer-streaming.md) |
| Live segments as pipeline operand | [segmentbuffer-streaming.md](segmentbuffer-streaming.md) |

Internal design notes (overload, registry): [internal/live-overload.md](internal/live-overload.md).

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.

