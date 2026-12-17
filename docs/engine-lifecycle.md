# Engine lifecycle

The one lifecycle page of every engine module (STT, VAD, KWS, TTS, diarization, speaker embedding, language id, audio tagging, enhancement, separation, punctuation, OCR, alignment). The module docs link here and keep only what differs per module: whether a run has a cancel hook, whether the module has a live pipeline, and its error codes (`<MOD>_*`, with the module prefix, for example `STT_INSTANCE_BUSY`).

## One engine per instance id

An instance id names one native engine in a process-wide registry per module (the same code on Android and iOS: `common/init/SoEngineRegistry.h`). Every use of the engine (an offline run, a stream call, a live pipeline, an info call) holds a lease on it while it runs; the engine is freed when its last lease ends.

## Init and re-init

The native init (the first one of an id and every later one) does these steps, in this order:

1. **Resolve before release.** The new options are resolved completely first (envelope, option rows, model kind, model detection with the quantization, path validation). An invalid option or a model that is not found rejects with `<MOD>_INVALID_ARGUMENT` / `<MOD>_INIT_FAILED` and leaves a running engine of the id untouched.
2. **One init at a time.** The registry answers `<MOD>_INSTANCE_BUSY` to an init of an id while another init of it runs. From JS this does not happen: the bridges run lifecycle calls one after another (see [Call order of lifecycle calls](#call-order-of-lifecycle-calls)), so a second init waits for the first instead. Busy is an init answer only: a destroy never answers it.
3. **Quiesce.** The live pipeline of the id is stopped (it ends as `stopped`, never as `<MOD>_CANCELLED`) and every cancellable offline run of the id is cancelled (see the cancel table below).
4. **Drain.** The init waits for the uses of the old engine, and for every pending release of the module's registry (the engine of a destroyed id, also while it is still in use; the old engine of another re-init; an engine that a destroy discarded while its init ran), to end, at most 10 s together. Once the init reaches the front of the load queue, it checks for pending releases again under the same deadline, before releasing the old engine. A wait that times out rejects with `<MOD>_INSTANCE_BUSY`; nothing is released or loaded, the engine is as it was. This drain timeout is the only way an init from JS ends as busy.
5. **Release, then load.** The old engine is released and only then the new one is loaded, so two copies of a model never coexist (a large model next to the old one could exhaust the memory of a low-RAM phone). Loads of one registry run one after the other.

Model selection errors use consistent wording for missing custom paths, missing auto model folders, and invalid model types. Detection errors include details from the model detector when available. A detected model incompatible with the requested engine direction rejects with the feature’s `<MOD>_INVALID_ARGUMENT` and a message that names the detected incompatibility, the factory, and the direction it requires.

When the load of a re-init fails the id stays registered without an engine: every call on it rejects with `<MOD>_INSTANCE_NOT_FOUND` until an init succeeds or the id is destroyed. A failed first init leaves no id behind.

## Destroy

A destroy is immediate and never busy. The id is gone at once, a live pipeline of it stops, a cancellable run is cancelled, and the engine is freed when the last use that is still running ends (a run without a cancel hook finishes on its lease). A destroy that is called while an init of the id is still loading waits for that init (call order below) and then removes the id it created. Only a caller that bypasses the bridges' lifecycle order reaches the registry's own handling of that race (the loading init releases what it loaded and answers `<MOD>_INSTANCE_NOT_FOUND`).

On Android and iOS, a native destroy that runs out of memory rejects with `<MOD>_OUT_OF_MEMORY`. Other unexpected native destroy failures reject with `<MOD>_DESTROY_FAILED`. If the last use ends after the promise resolves, the SDK logs any release failure then.

## JS after destroy versus native unknown id

Two codes, one rule for every module:

| Code | Raised by | When |
| --- | --- | --- |
| `<MOD>_DESTROYED` | the TypeScript engine object | A method of an engine object after its own `destroy()` (no native call is made). |
| `<MOD>_INSTANCE_NOT_FOUND` | native | An id without a usable engine: never initialized, destroyed natively, or its re-init failed. |

## Call order of lifecycle calls

Init, re-init and destroy are serialized by the bridge before they reach the registry, so JS sees one order per call sequence:

- **iOS**: one serial queue per feature (`SherpaOnnxRunModelLifecycle`, for example `vad`, `stt`, `streamingStt`). Lifecycle calls of different instance ids of one feature run one after another, so two inits of different ids load one after the other, never together; features do not wait for each other.
- **Android**: one lifecycle chain per instance (see [Android queues](#android-queues)); inits of different ids run in parallel.

On both platforms a second init of an id waits for the first (it is not rejected as busy), and a destroy waits for an init that is queued before it. Runs and stream calls are not lifecycle calls: a destroy never waits for them.

## Callbacks

One rule for every callback an SDK call takes:

- **Notifications** (`onProgress`, `onLanguageChanged`, event listeners): a throw is ignored (development builds warn once), so a listener never fails the operation it observes. `onProgress` goes through `reportProgress`, listeners through `dispatchSafely`.
- **Data consumers** (`onSegment` of the offline language-id and audio-tagging runs, `onLabeled`, `onVerified`, `onDocument`): the caller builds its result from what they receive, so a throw fails the run with `ORCHESTRATION_CONSUMER_FAILED` (the message names the callback and keeps the original message, the original error is `cause`). Calls go through `callDataConsumer`.
- The segment callbacks of the transcription, voice-activity and offline text-to-speech runs (`onSegment`, `onNonSpeakableSegment`) are notifications: their result is the output buffer, so a throw is ignored.

## Cancel at the quiesce step

One rule for every module. The quiesce of a re-init or a destroy cancels every cancellable offline run of the id: the run rejects `<MOD>_CANCELLED` (its model run itself is not interruptible, it ends at its next checkpoint). The cancel is per run, never per engine, and nothing at the start of a run clears it (`common/SoRunTracker.h`). A run without a cancel hook finishes on its lease; the re-init then drains it (bounded wait) or answers `<MOD>_INSTANCE_BUSY`. The cancel is done before the re-init knows whether it will succeed: when the init then answers busy, the cancelled runs are not restored and the engine is unchanged. A run that starts after the destroy is `<MOD>_INSTANCE_NOT_FOUND`, not cancelled.

| Module | Cancellable at the quiesce | Code | No hook (finishes on its lease) |
| --- | --- | --- | --- |
| Diarization offline | `diarize` (`signal`, destroy, re-init) | `DIARIZATION_CANCELLED` | `recluster`, `getClusterEmbeddings` |
| OCR | every `recognize` (queued ones reject at once) | `OCR_CANCELLED` | none |
| TTS | `synthesize` with an `operationId` (stops at the next chunk) | `TTS_CANCELLED` | a synthesis without an `operationId`, `getSampleRate`, ... |
| Speaker embedding | an extractor compute with an `operationId` | `SPEAKER_EMBEDDING_CANCELLED` | a compute without an `operationId`; managers have no cancellable run |
| STT, VAD, KWS, language id, audio tagging, enhancement, separation, punctuation, alignment, streaming diarization | none | none | all runs and stream calls |

## Live pipelines

A live pipeline holds the engine for its whole run. A destroy or re-init of the engine stops it (`stopped`, no error). A start follows one order on both platforms: reserve the instance, lease the engines and buffers, register the worker, commit. A commit that fails (a quiesce ran since the reservation) stops the start's own worker and answers `<MOD>_INSTANCE_NOT_FOUND`.

Why two implementations of the reservation: the iOS bridges include the C++ header `common/SoStartReservations.h` (through `ios/livePipeline/SoInstancePipelines.h`). The Android live starts are Kotlin and implement the same reserve / commit / revoke operations in `InstancePipelines.kt`, so a start does not cross JNI twice for bookkeeping that has no native state. The two are kept in step by `src/__tests__/liveStartReservationOrder.test.ts` (reserve first, false-commit rejection, on every start entry point) and the Kotlin `InstancePipelinesReservationTest`.

## Android queues

Each engine module routes its calls through two per-instance chains (`InstanceQueues`, keys `L:<key>` and `R:<key>`):

- **lifecycle**: init, re-init (param update) and destroy of one instance, in call order. A destroy never overtakes an init that is still loading.
- **run**: runs of one instance (offline run, live start, chunk call), in call order.

The two chains never wait for each other: a destroy resolves at once while a run goes on, and a long run never delays an init. Instances with different ids run in parallel. A block that cannot run any more (the module shut down while it was queued) is dropped through its `onDropped`, which frees what it holds and settles its promise.

### Documented queue exceptions

Two call groups on Android are deliberately not on `InstanceQueues`:

- **Speaker embedding manager operations** (create, add, remove, search, verify, queries, destroy). A manager is a small named-speaker table: each call is short and holds its native lease only around the one table operation (never around an embedding compute); all but create and destroy settle at once. Create and destroy run their quiesce step (stopping the live speaker identification pipelines of that manager) synchronously on the module thread, so they settle when those pipelines have stopped. Queueing them under the extractor's key would make a search wait behind a running extraction, and a key of their own would add a thread hop to calls that take microseconds. Ordering is kept by the calls being awaited in JS and by the shared native registry (a destroy while an operation runs frees the manager when that operation ends).
- **TTS batch synthesis.** `synthesizeTts` runs on one single-thread executor per module instance (not process-wide), so the synthesis of different TTS instances of that module is serialized. When the module shuts down, queued syntheses settle as `TTS_CANCELLED` (the same code and `AbortError` shape as a cancel) and close their cancel leases; a running one finishes first. That caps the memory and CPU of model runs on a small phone (the chains above run different instances in parallel), and it keeps the module thread free. The cancel lease of an `operationId` is taken on the module thread before the task is queued, so a cancel always finds it. Native re-init and destroy do not depend on this executor: they cancel or wait through the engine lease.

## Module shutdown and iOS reload

On iOS, `invalidate` requests a stop for live pipelines and cancels tracked runs. It shuts down all 18 process-wide registries for offline and streaming STT, TTS, VAD, KWS, language ID, audio tagging, offline and online enhancement, separation, offline and streaming diarization, OCR, speaker embedding extractors and managers, offline and online punctuation, and alignment. Android shuts down the same registries through each module's `nativeShutdownAll`.

Shutdown does not wait for leases or pipeline completion. Each registry detaches all its ids at once and releases idle engines immediately. A leased engine is released by its last use. New calls cannot lease a detached engine, and an init already in progress cannot publish into the reloaded registry. Until pending releases finish, a new init in that registry waits under its own 10-second drain deadline and can return `<MOD>_INSTANCE_BUSY`.

Each module has its own shutdown flag. Its completion watchers stop workers when that flag is set, including workers that start after the module shuts down. Android also checks the flag when a start commits. A replacement module has a separate flag even if it was created before the old module shut down.

Shutdown logs cleanup errors and continues with the other engines and registries.
