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
| **`stop()`** | **Cancel**: tear down the worker, unblock waits. It ends the worker at its next step boundary; a model call already running (for example one TTS sentence) finishes first, see [native-offline-inference-cancel-future-work.md](future-work/native-offline-inference-cancel-future-work.md). | Use for user cancel or when you will release buffers immediately. After stop (or completion), the handle is **terminal**; a late `stop()` is a harmless no-op on both platforms. |
| **`flush()`** | **Soft barrier**: “drain remaining work now” — exact semantics **differ by feature** (tail audio, tail text segments, segmentation `flushFinal`, …). | Call when inputs are **logically complete** (e.g. mic stopped, live text **finalized**) so the worker can emit **final** partials/segments/chunks. **Not** a substitute for buffer `finalize*` if the feature still expects more commits. |
| **`reset()`** | Clear **internal stream state** of the model/worker where supported; may **not** stop the pipeline. | Use for “new utterance / same session” patterns when the feature documents it. |
| **`getStatus()`** | Snapshot: `isRunning`, chunk counts, `unitsRead` / `unitsWritten`, `error`, `errorCode` (the module's code for `error`, for example `STT_OUT_OF_MEMORY`; `null` when the failure has none), `errorProvider` (the execution provider of a `<MODULE>_PROVIDER_FAILED` failure; absent otherwise) and `errorBuffer` (`{ bufferId, bufferRole, bufferKind }` of the buffer the failure names, e.g. an output that was released; `null` otherwise). | Polling, debug UI, tests. |

**`completed` rejection code:** when the worker fails, `completed` rejects with an `Error` whose `code` is the **module's own code** for that failure (for example `STT_OUT_OF_MEMORY`, `KWS_INTERNAL_ERROR`, `VAD_INTERNAL_ERROR`, `DIARIZATION_FAILED`) and whose `completion` property holds the payload. `PIPELINE_FAILED` is only the **fallback** used when native sends no code. A pipeline that cannot be **started** rejects `enhance` / `spot` / `start` with the module's start code (some modules use `PIPELINE_FAILED` there). The same code is on `getStatus().errorCode`.

**Observing `completed`:** the SDK marks `completed` as handled, so a failed pipeline whose handle nobody awaits does not raise an "unhandled promise rejection". Await it (or chain `.then`/`.catch`) when the failure matters; `getStatus()` and the `streamingPipelineCompleted` event carry the same code.

**Stop versus failure:** if a worker already failed (for example `STT_OUT_OF_MEMORY`) when `stop()` is called, `completed` rejects with that failure and its code, not with `reason: 'stopped'`. A failure that is a consequence of the stop itself, or that happens after the stop request, still completes with `reason: 'stopped'`. Same on Android and iOS.

**Concurrent controls on iOS.** Online STT, KWS, enhancement, VAD, diarization and punctuation process native flush and reset requests in order between input steps. If stop wins, the current step or command can finish. Punctuation checks for stop between segments during flush and between batches during reset. Requests already sent to a running worker that miss its last step resolve without modifying the engine, including punctuation requests. Await a flush before stopping if you need its output. Stop waits for the worker to release its input and engine. Previously posted events and the separate completion event can still reach JavaScript afterward. VAD queue depth counts only waiting commands and returns to zero on exit.

**Calls on a finished handle:** the calls are not sent to native. `flush()` on a pipeline that ended normally or was stopped **resolves** (nothing left to flush), so the flow `flush()` → `stop()` → `await completed` works when the pipeline drained on its own first. `reset()` on such a pipeline rejects with `PIPELINE_NOT_RUNNING`. A pipeline that **failed** rejects both with that failure: the same `Error` shape as `completed` (`code` = module code such as `PUNCTUATION_OUT_OF_MEMORY`, `completion` = payload), not a "Pipeline not found" error. Native answers the same way when the call reaches it after the pipeline finished (a call that raced the completion), so the result does not depend on event timing: the rejection code is the stored `errorCode`, else `PIPELINE_FAILED`, and `userInfo` is `{ provider, phase: 'run' }` for a `<MODULE>_PROVIDER_FAILED` failure, else the buffer the failure names, the same `code` and `userInfo` as the rejection of `completed` (the `completion` property is present when JavaScript has seen the completion event; a call that raced it is mapped to that same Error). JavaScript reads neither from the message; native reads the provider with one shared reader and never reads the code from text. `stop()` is a no-op on a finished pipeline and `getStatus()` resolves with the final state (`isRunning: false`); an id that never existed rejects with `PIPELINE_NOT_FOUND` (Android: `stop` on an unknown id is a no-op). Applies to every module that returns a pipeline handle, on Android and iOS, with one difference for VAD: its `stop()` follows these rules, but its `flush()`, `reset()` and `getStatus()` always go to the VAD natives (`flushVad`, `resetVad`, `getVadPipelineStatus`), which answer for a finished pipeline themselves, so JavaScript does not short-circuit them.

**Cleanup of a pipeline handle:** every pipeline handle (all modules, one shared implementation) cleans up once, on the first way the pipeline can end: it completes, `completed` rejects, `stop()` fails, or the engine is destroyed (which stops it). A successful `stop()` waits for the completion (`reason: 'stopped'`), and the completion drives the cleanup, so the events of the tail of the pipeline (iOS resolves the native stop before them) still reach the handle's listeners. The cleanup runs in this order: the handle's event listeners are removed (`onSegment`, `onKeyword`, ...), the attached segmentation engine is detached (`segmentation.mode: 'auto'`), then module work (for example finalizing the labeled segments of speaker identification). A failed native `stop()` cleans up at once, because no completion is to be expected. If the completion of a successful `stop()` does not arrive within 10 s (a dropped event), the handle asks the native status once: a pipeline that is not running (or unknown) ends as `'stopped'` and the cleanup runs; one that still runs is waited for (a long last native step can delay the end), with one status check per 10 s. Only when the status cannot be read three times in a row does `stop()` run the cleanup and reject with `PIPELINE_STOP_FAILED`. The cleanup never runs twice; a later `stop()` or the late native completion does nothing more. The module work of the cleanup must not call the engine's `destroy()`.

**`flushFinal` policy (one for every module):** "stop = cancel + detach, flush = detach(`flushFinal: true`) + drain". The detach commits the last open segment (`flushFinal: true`) only when the pipeline ended by itself (`completed`, `outputFinalized`). It drops it (`flushFinal: false`) when the pipeline was stopped, ended with an error, `stop()` failed or the start failed after the segmentation engine was attached: a cancelled run has no use for a half segment, and a failed pipeline cannot use it. Every module follows it: STT, TTS, punctuation (offline overload and streaming), enhancement (offline overload and streaming), separation, language identification, speaker identification and audio tagging. The worker of an offline-engine live overload owns its detach on both platforms (it commits the last segment when its input ended); the detach of the JavaScript handle is a safety net for the ways the worker cannot reach (a failed stop, a failed start).

```ts
const handle = await stt.transcribe(audioIn, textOut, { segmentation: { mode: 'auto', policy } });
await handle.stop(); // the pipeline ended; the segmentation engine is detached (flushFinal: false), also if the pipeline had completed before
```

**Destroying an engine that runs a pipeline:** `destroy()` of every engine that can own a live pipeline (STT, TTS, punctuation, enhancement, separation, language identification, audio tagging, speaker identification, keyword spotting, diarization, VAD) first stops the pipeline it started last (the handle's own `stop()`, so the cleanup above runs), then frees the native engine. Concurrent `destroy()` calls share one native call. When the native free fails, the next `destroy()` tries it again. Every other call on a destroyed engine rejects with the module's `<MODULE>_DESTROYED` code.

**`completed` typing:** Pipeline handles expose **`Promise<StreamingPipelineCompletion>`** (see `StreamingPipelineHandle` in `react-native-sherpa-onnx/audiobuffer`).

**Ordering (rule of thumb):** finish feeding **buffers** (stop mic, **`finalizeLive*Buffer`** on inputs that define end-of-stream — for live audio, `finalizeLiveAudioBuffer` returns **`LiveAudioBufferFinishedRef`** with fresh `info`), then call **`pipeline.flush()`** so workers can process **tails**, then **`pipeline.stop()`** if you still need an explicit cancel, then **`await pipeline.completed`** when you care about the completion payload. **VAD** and **streaming enhancement** document **exceptions** (e.g. finalize already triggers terminal drain — do not double-flush blindly).

**Starting on a finalized buffer:** every live input and every live output of a pipeline start must still be recording. A finalized live buffer rejects the start with the module's `<MODULE>_BUFFER_NOT_RECORDING` code (for example `STT_BUFFER_NOT_RECORDING`, `VAD_BUFFER_NOT_RECORDING`, `DIARIZATION_BUFFER_NOT_RECORDING`, `PUNCTUATION_BUFFER_NOT_RECORDING`) and nothing runs. The PCM player also plays a finished buffer. The segment buffer an offline-engine live overload reads has no state requirement. With `segmentation.mode: 'auto'` the live overload attaches the segmentation engine first, so a finalized live input answers `SEGMENTATION_BUFFER_NOT_RECORDING`. To process a recording that is already finalized, move it into an offline buffer and use the offline API of the feature.

## Coded errors

- Import `PipelineErrorCode` as a type from `react-native-sherpa-onnx` for the corresponding code strings.
- The root also exports `OrchestrationErrorCode` for [offline pipeline orchestration](feature-pipelines.md#pipeline-errors).

Every error the SDK throws in JavaScript has the shape of a native rejection: an `Error` whose `code` is a catalog code and whose message starts with it, `CODE: detail`. The code is never added twice. JavaScript builds every such error with one builder (`sdkError(code, message)`), and a source guard in the tests fails on any other way to make an error or to reject (`new Error`, `Error(`, an alias of `Error`, a thrown literal, `Promise.reject` of a non-error, a class that extends `Error` outside the SDK error classes, a code that is not a catalog value). A native rejection that JavaScript normalizes (a document, PDF, image or alignment call) keeps its code and `userInfo`, and the native error is its `cause`.

```ts
try { await engine.destroy(); await engine.spot(audioIn, textOut); }
catch (e) { console.log(e.code); } // 'KWS_DESTROYED'
```

## Start validation

A pipeline start (`start*Pipeline`, the live overload of an offline engine, `createPcmPlayer`) rejects a buffer that does not qualify with one code per condition:

| Condition | Code |
| --- | --- |
| Unknown or released id | `<MODULE>_BUFFER_NOT_FOUND` |
| Buffer of another kind | `<MODULE>_BUFFER_KIND_MISMATCH` |
| Live input or live output not recording | `<MODULE>_BUFFER_NOT_RECORDING` (every starter except the PCM player) |
| Sample rate does not match | `<MODULE>_SAMPLE_RATE_MISMATCH` (STT, KWS, VAD, diarization, enhancement, separation, TTS) |
| Not mono | `PCM_PLAYER_CHANNEL_COUNT_MISMATCH` |

A live audio buffer that was moved into an offline buffer rejects with `AUDIO_BUFFER_INVALIDATED`.

The failing buffer is in the rejection's `userInfo` as `bufferId`, `bufferRole` (`'input'`, `'output'` or `'auxiliary'`) and `bufferKind` (`'liveAudio'`, `'offlineAudio'`, `'liveText'`, `'offlineText'`, `'liveSegment'` or `'offlineSegment'`; for a `*_BUFFER_KIND_MISMATCH` the kind the buffer is, else the kind the role asked for).

```ts
try { await engine.spot(audioIn, textOut); }
catch (e) { console.log(e.userInfo?.bufferRole, e.userInfo?.bufferId); }
```

Checks run in this order on both platforms: arguments, instance, buffers in order (inputs first; per buffer: not found or moved, kind, state, sample rate, channels), busy, engine, worker.

Busy policy: STT (streaming and live overload), KWS, TTS and VAD reject a second start on the same instance with `<MODULE>_PIPELINE_ALREADY_RUNNING`; the streaming STT, KWS and VAD engines check it in JavaScript before any native call, and of two starts that begin at the same moment the second is rejected without a native call. On iOS, streaming STT, KWS and live TTS also reject with that code if the previous worker is still running after cleanup. Every other starter stops the running pipeline of the same instance, whose `completed` resolves with `reason: 'stopped'`, and then starts. If the old pipeline has not stopped after the wait (up to 120 s), the new start is rejected with the module's `<MODULE>_PIPELINE_ALREADY_RUNNING` instead of running next to it on the same engine. The PCM player has no busy policy (each `createPcmPlayer` call makes its own player).

When an output buffer is finalized while a pipeline runs, the pipeline ends at its next write into it, normally, and `completed` resolves with `reason: 'outputFinalized'`. Only a failed write into the finalized output ends it this way; any other failure (out of memory, an engine error) keeps its own reason and error code.

When an output buffer is released while a pipeline runs (live audio, text or segment output, also one that was finalized first), the pipeline ends at its next write into it and `completed` rejects (`reason: 'error'`) with the module's not-found code, for example `STT_BUFFER_NOT_FOUND`; a live audio output moved into an offline buffer rejects with `AUDIO_BUFFER_INVALIDATED`. The error's `userInfo` names the buffer (`bufferId`, `bufferRole: 'output'`, `bufferKind`):

```ts
try { await handle.completed; }
catch (e) { if (e.userInfo?.bufferRole === 'output') console.log('output gone', e.userInfo.bufferId); }
```

When an input buffer goes away while a pipeline runs, the pipeline ends instead of waiting for more input. `completed` rejects (`reason: 'error'`) with the input's code:

| Input | Gone | Code |
| --- | --- | --- |
| Live audio | released while it still records | `AUDIO_BUFFER_INVALIDATED` |
| Live text | released | `TEXT_BUFFER_NOT_FOUND` |
| Live segment buffer an overload reads (`segmentLiveBufferId`) | released | `SEGMENT_BUFFER_NOT_FOUND` |

A live audio input that was finalized first is read to its end: the pipeline completes normally, also when the id is released or moved into an offline buffer meanwhile. While a pipeline reads it through a cursor (STT, KWS, VAD, diarization and enhancement streaming), a move is refused with `AUDIO_TRANSFER_CURSORS_ACTIVE` until the pipeline is done. A text or segment input must stay until `completed` settles: its release ends the pipeline, finished or not. This also holds right after the pipeline read the last segment of a finished text or segment input: a release before the pipeline's next look ends it with the gone code although nothing was left to read, a release after it lets it complete. Release such an input only after `completed` settled.

A live buffer that is released (or a live audio buffer that is moved) takes no more data from anyone, also from a producer that still holds it: a microphone capture or file ingest into it stops, and a pipeline writing into it as its output ends at its next write with the output's not-found code (above).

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

## Error codes

| Code | Meaning |
| --- | --- |
| `PIPELINE_FAILED` | A pipeline start failed in a way no more specific code covers. |
| `PIPELINE_FLUSH_FAILED` | Flushing the pipeline failed. |
| `PIPELINE_NOT_FOUND` | The pipeline id is unknown or the pipeline already ended. |
| `PIPELINE_NOT_RUNNING` | The pipeline is not running (it ended, or failed with the code in the message). |
| `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` | A live pipeline of an offline engine was started without `segmentation`, or without `attachedSegmentationEngineId` / `segmentLiveBufferId`. |
| `PIPELINE_RESET_FAILED` | Resetting the pipeline failed. |
| `PIPELINE_STATUS_FAILED` | Reading the pipeline status failed. |
| `PIPELINE_STOP_FAILED` | Stopping the pipeline failed, or after a successful stop no completion arrived and the pipeline status could not be read three times in a row. |
