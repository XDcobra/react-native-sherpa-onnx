# Engine lifecycle

The one lifecycle page of every engine module (STT, VAD, KWS, TTS, diarization, speaker embedding, language id, audio tagging, enhancement, separation, punctuation, OCR, alignment). The module docs link here and keep only what differs per module: whether a run has a cancel hook, whether the module has a live pipeline, and its error codes (`<MOD>_*`, with the module prefix, for example `STT_INSTANCE_BUSY`).

## One engine per instance id

An instance id names one native engine in a process-wide registry per module (the same code on Android and iOS: `common/init/SoEngineRegistry.h`). Every use of the engine (an offline run, a stream call, a live pipeline, an info call) holds a lease on it while it runs; the engine is freed when its last lease ends.

## Init and re-init

The native init (the first one of an id and every later one) does these steps, in this order:

1. **Resolve before release.** The new options are resolved completely first (envelope, option rows, model kind, model detection with the quantization, path validation). An invalid option or a model that is not found rejects with `<MOD>_INVALID_ARGUMENT` / `<MOD>_INIT_FAILED` and leaves a running engine of the id untouched.
2. **Busy check.** A second init of an id while one runs, rejects with `<MOD>_INSTANCE_BUSY`. Busy is an init answer only: a destroy never answers it.
3. **Quiesce.** The live pipeline of the id is stopped (it ends as `stopped`, never as `<MOD>_CANCELLED`) and every cancellable offline run of the id is cancelled (see the cancel table below).
4. **Drain.** The init waits for the uses of the old engine (and for the release of a destroyed instance's engine that is still in use) to end, at most 10 s. A wait that times out rejects with `<MOD>_INSTANCE_BUSY`; nothing is released or loaded, the engine is as it was.
5. **Release, then load.** The old engine is released and only then the new one is loaded, so two copies of a model never coexist (a large model next to the old one could exhaust the memory of a low-RAM phone). Loads of one registry run one after the other.

When the load fails the id stays registered without an engine: every call on it rejects with `<MOD>_INSTANCE_NOT_FOUND` until an init succeeds or the id is destroyed.

## Destroy

A destroy is immediate and never busy. The id is gone at once, a live pipeline of it stops, a cancellable run is cancelled, and the engine is freed when the last use that is still running ends (a run without a cancel hook finishes on its lease). An init that was still loading when the destroy came releases what it loaded and rejects with `<MOD>_INSTANCE_NOT_FOUND`.

## JS after destroy versus native unknown id

Two codes, one rule for every module:

| Code | Raised by | When |
| --- | --- | --- |
| `<MOD>_DESTROYED` | the TypeScript engine object | A method of an engine object after its own `destroy()` (no native call is made). |
| `<MOD>_INSTANCE_NOT_FOUND` | native | An id without a usable engine: never initialized, destroyed natively, or its re-init failed. |

## Cancel at the quiesce step

One rule for every module. The quiesce of a re-init or a destroy cancels every cancellable offline run of the id: the run rejects `<MOD>_CANCELLED` (its model run itself is not interruptible, it ends at its next checkpoint). The cancel is per run, never per engine, and nothing at the start of a run clears it (`common/SoRunTracker.h`). A run without a cancel hook finishes on its lease; the re-init then drains it (bounded wait) or answers `<MOD>_INSTANCE_BUSY`. The cancel is done before the re-init knows whether it will succeed: when the init then answers busy, the cancelled runs are not restored and the engine is unchanged. A run that starts after the destroy is `<MOD>_INSTANCE_NOT_FOUND`, not cancelled.

| Module | Cancellable at the quiesce | Code | No hook (finishes on its lease) |
| --- | --- | --- | --- |
| Diarization offline | `diarize` (also `cancelDiarization`, the `signal`) | `DIARIZATION_CANCELLED` | `recluster`, `getClusterEmbeddings` |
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

## iOS

The iOS bridges run the same native registries and cancel rule. A module `invalidate` (JS reload) removes every engine of the process registry of a module with a bounded wait for the runs that still use one: the reloaded JS context cannot reach the old ids, and engines left behind would keep their models in memory.
