# Audio tagging (offline)

## Introduction

On-device **sound-event tagging** with CED or Zipformer packs. Returns a ranked top-K list of AudioSet-style labels with probabilities (e.g. `Speech`, `Music`, `Siren`) — not a transcript and not wake-phrase spotting. Use oneshot for short clips or segmented Auto mode for long audio; continuous mic/file use is the [live overload](audio-tagging-live.md).

Import path: **`react-native-sherpa-onnx/audio-tagging`**.

## Quick start — oneshot

```ts
import {
  createAudioTagging,
  detectAudioTaggingModel,
} from 'react-native-sherpa-onnx/audio-tagging';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

const modelDir = {
  kind: 'fs' as const,
  path: '/absolute/path/to/sherpa-onnx-ced-mini-audio-tagging-2024-04-19',
};

const det = await detectAudioTaggingModel(modelDir, { modelType: 'auto' });
if (!det.success) {
  throw new Error(det.error ?? 'Audio tagging detection failed');
}

const tagger = await createAudioTagging({
  modelSource: modelDir,
  quantization: det.quantization ?? 'auto',
  topK: 5,
  numThreads: 2,
});

try {
  const audio = await createOfflineAudioBufferFromFile({
    kind: 'fs',
    path: '/absolute/path/clip.wav',
  });
  // Omit segmentation / mode 'off' → oneshot.
  const result = await tagger.tag(audio);
  console.log(result.primary?.name, result.events);
  await releasePipelineAudioBuffer(audio);
} finally {
  await tagger.destroy();
}
```

## Quick start — segmented (long audio)

```ts
import { DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY } from 'react-native-sherpa-onnx/audio-tagging';

const result = await tagger.tag(audio, {
  topK: 5,
  segmentation: {
    mode: 'auto',
    // Or DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY (minSegmentMs: 1500)
    policy: {
      evaluator: 'speech_energy_silence',
      silenceThresholdMs: 500,
      energyThresholdDb: -40,
      minSegmentMs: 1500,
      maxSegmentMs: 25000,
      hangoverMs: 300,
    },
  },
  onProgress: (p) =>
    console.log(`${p.currentSegment + 1}/${p.totalSegments}`),
  onSegment: (e) =>
    console.log('#', e.segmentIndex, e.result.primary?.name, e.durationUs),
});

console.log(result.totalSegments, result.processingTimeMs, result.segments.length);
```

Offline Auto supports **`speech_energy_silence` only**. `continuous_frames` is for [live overload](audio-tagging-live.md). Speech-only VAD evaluators (`speech_vad_model`, `speech_pyannote_segmentation`) are **not** supported — they can miss non-speech events such as sirens or music.

Optional empty `targetSegmentBuffer` attaches `AudioTaggingSpeechSegmentPayload` for downstream pipelines. `segmentation.mode: 'manual'` is rejected (`AUDIO_TAGGING_INVALID_ARGUMENT`).

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`OfflineAudioBuffer`](audiobuffer-offline.md) | Short clip (oneshot) or long-form (segmented) |
| **Segments out (optional)** | [`OfflineSegmentBuffer`](segmentbuffer-offline.md) | `payload.source: 'audioTagging'`, `primaryName`, `events` |
| **Return** | `AudioTaggingResult` / `SegmentedAudioTaggingResult` | Oneshot vs `mode: 'auto'` |
| **Engine** | `AudioTaggingEngine` via `createAudioTagging` | `tag` oneshot / segmented |

## Segmentation (Optional)

Long or mixed-content audio in one `tag` call can miss localized events. Auto mode splits the audio buffer into spans via energy-silence detection, tags each span independently, and returns per-segment results — better temporal resolution at the cost of extra compute passes.

**Modes:** `'off'` (default — whole clip in one pass) | `'auto'` (policy-driven spans). `'manual'` is not supported.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `speech_energy_silence` | ✅ **Default** | `DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY` (`minSegmentMs: 1500`) |
| `continuous_frames` | ❌ | Streaming-only; rejected for offline audio tagging |
| `speech_vad_model` | ❌ | Speech-only windows miss sirens, music, and other non-speech events |
| `speech_pyannote_segmentation` | ❌ | Same reason — speech-only cuts |

```ts
const result = await tagger.tag(audio, {
  segmentation: {
    mode: 'auto',
    // policy defaults to DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY
  },
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Live path: [audio-tagging-live.md](audio-tagging-live.md#segmentation-mandatory).

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `ced` | CED ONNX + `class_labels_indices.csv` | `model`, `labels` |
| `zipformer` | Zipformer AT ONNX + `class_labels_indices.csv` | `model`, `labels` |

Validate category: **`audioTagging`**. Overview: [README — Audio Tagging](../README.md#supported-model-types) · detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.AudioTagging`).

## API reference

### `detectAudioTaggingModel(source, options?)`

File-based detection **without** initializing the engine. Prefer before `createAudioTagging` to confirm pack layout and quantization. Unified detection: [model-detect.md](model-detect.md).

Packs must include exactly one of CED or Zipformer ONNX **plus** `class_labels_indices.csv`. These packs are **not** interchangeable with ASR or KWS zipformer packs.

```ts
function detectAudioTaggingModel(
  source: FileSource,
  options?: AudioTaggingDetectOptions
): Promise<AudioTaggingDetectModelResult>;
```

```ts
const det = await detectAudioTaggingModel(
  { kind: 'fs', path: '/path/to/sherpa-onnx-ced-mini-audio-tagging-2024-04-19' },
  { modelType: 'auto' }
);
if (!det.success) throw new Error(det.error ?? 'Audio tagging detection failed');
```

### `createAudioTagging(options)`

Creates an `AudioTaggingEngine`. Init modes: **`auto`** (default — `modelSource` + optional `modelType` / `quantization`) or **`custom`** (`modelType: 'ced' | 'zipformer'` + `customConfig: { model, labels }`). Shared tuning: `topK`, `numThreads`, `provider`, `debug`.

```ts
function createAudioTagging(
  options: AudioTaggingInitializeOptions
): Promise<AudioTaggingEngine>;
```

```ts
const tagger = await createAudioTagging({
  modelSource: { kind: 'fs', path: '/path/to/ced-mini' },
  quantization: 'auto',
  topK: 5,
});
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `topK` | whole number, default 5 (below 1 = default); the top-K of every `tag` call that sets none |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |

An option value that is not usable rejects with `AUDIO_TAGGING_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`topK: 2.5`; it is never rounded), a number that is not finite, or a value of the wrong type; so does a custom init with `customConfig` paths missing. The native init detects the model of `modelSource` itself (one call), and `quantization` is honoured on both platforms (a pack without that file falls back per file to the files it has). An auto init picks the model kind from `modelType`, else from the pack's directory name (`ced`, `zipformer` or `audio-tagging`); a pack whose name gives no kind rejects with `AUDIO_TAGGING_INIT_FAILED`, there is no silent default kind: pass `modelType`. A model that cannot be found, detected or loaded rejects with `AUDIO_TAGGING_INIT_FAILED`, `AUDIO_TAGGING_PROVIDER_FAILED` or `AUDIO_TAGGING_OUT_OF_MEMORY`.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `AUDIO_TAGGING_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `AUDIO_TAGGING_INSTANCE_BUSY`. Offline and live use of one engine are one registry.

**Re-init and destroy while a run is going on.** A tag run (`tag`) has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A re-init waits for it, a destroy does not ([engine lifecycle](engine-lifecycle.md#destroy)).

### `tagger.tag(audio, options?)` — oneshot

Whole-clip offline compute. Omit `segmentation` or set `mode: 'off'`. Optional per-call `topK`. Does **not** emit `onProgress` / `onSegment`.

```ts
tag(
  audio: OfflineAudioBufferIdSource,
  options?: AudioTaggingTagOptions & { segmentation?: { mode?: 'off' } }
): Promise<AudioTaggingResult>;
```

```ts
const result = await tagger.tag(audio);
console.log(result.primary?.name, result.events.length);
```

### `tagger.tag(audio, options)` — segmented

`mode: 'auto'` + policy (`speech_energy_silence` only offline). Optional `onProgress` / `onSegment` / `targetSegmentBuffer` / `topK` / `errorRecovery`.

```ts
tag(
  audio: OfflineAudioBufferIdSource,
  options: AudioTaggingTagOptions & {
    segmentation: { mode: 'auto'; policy?: SegmentationPolicy };
  }
): Promise<SegmentedAudioTaggingResult>;
```

```ts
const result = await tagger.tag(audio, {
  segmentation: { mode: 'auto', policy: DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY },
  onSegment: (e) => console.log(e.segmentIndex, e.result.primary?.name),
});
```

**Per-segment results.** `onSegment` gets each tagged span with its position in the input audio: `segmentIndex`, `segmentCount`, `startUs`, `endUs`, `durationUs` and `result`.

**Cancel.** Pass an `AbortSignal` as `signal`. It is checked before the call starts and before each segment. A segment that is already running in native code finishes first, so a run stops at segment granularity; in oneshot mode only an abort before the start has an effect. On abort the promise rejects with an error whose `name` is `'AbortError'` and `code` is `'ORCHESTRATION_CANCELLED'` (check with `isOrchestrationCancelledError`), the SDK releases its temporary segment buffers and `targetSegmentBuffer` stays empty. No `onProgress` or `onSegment` call follows the rejection. If the signal aborts while the last segment runs, the call still resolves.

```ts
import { isOrchestrationCancelledError } from 'react-native-sherpa-onnx/audio-tagging';

const controller = new AbortController();
try {
  await tagger.tag(audio, {
    segmentation: { mode: 'auto' },
    signal: controller.signal,
  });
} catch (e) {
  if (!isOrchestrationCancelledError(e)) throw e;
}
// elsewhere: controller.abort();
```

Live overload `tag(liveAudio, liveText, options)`: [audio-tagging-live.md](audio-tagging-live.md).

### `tagger.destroy()`

Releases the native instance. A destroy never waits and is never busy: the id is gone at once (a native call on it rejects with `AUDIO_TAGGING_INSTANCE_NOT_FOUND`; a method of the destroyed engine object throws `AUDIO_TAGGING_DESTROYED` in JS), the live pipeline of the engine ends as `stopped`, a tag run that is already running finishes on its engine, and the engine is released when the last such run ends. Destroying an unknown id resolves.

```ts
destroy(): Promise<void>;
```

```ts
await tagger.destroy();
```

## Speech payload (`source: 'audioTagging'`)

When you pass `targetSegmentBuffer`, each tagged span is appended as `kind: 'speech'` with this payload. Downstream code can filter on `payload.source === 'audioTagging'` without re-running the tagger.

```ts
{
  source: 'audioTagging';
  primaryName?: string;
  events?: Array<{ name: string; index: number; prob: number }>;
}
```

See [segmentbuffer-offline.md](segmentbuffer-offline.md).

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| File decode path | `OfflineAudioBuffer` (`off_*`) | Clip via `createOfflineAudioBufferFromFile(...)`. |
| Sample ingestion path | `OfflineAudioBuffer` (`off_*`) | App-owned PCM via `createOfflineAudioBufferFromSamples(...)`. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Oneshot / segmented result | `AudioTaggingResult` / `SegmentedAudioTaggingResult` | Primary label + top-K events. |
| Optional segment timeline | `OfflineSegmentBuffer` (`seg_off_*`) | `targetSegmentBuffer` with `payload.source: 'audioTagging'`. |
| Live overload | `LiveAudioBuffer` → `LiveTextBuffer` | Same engine: [audio-tagging-live.md](audio-tagging-live.md). |

```mermaid
flowchart LR
  A[OfflineAudioBuffer] --> B["createAudioTagging().tag"]
  B --> C[AudioTaggingResult]
  B --> D[Optional OfflineSegmentBuffer]
```

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `OrchestrationProgress` | start of each offline segment step | segmented only; oneshot: none. `currentSegmentStartUs` / `currentSegmentEndUs` give the segment position in the input audio (µs) |
| `onSegment` | `AudioTaggingSegmentEvent` | after each committed span is tagged | feature callback — already includes `result` / ranges in ms (no buffer pull); order: progress → tag → `onSegment` → optional segment append |

Shapes: [Types](#types).

```ts
await tagger.tag(audio, {
  segmentation: { mode: 'auto', policy: DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY },
  onProgress: (p) => console.log(p.currentSegment, p.totalSegments),
  // feature callback — already includes result (no pull):
  onSegment: (e) =>
    console.log(e.segmentIndex, e.startUs, e.endUs, e.result.primary?.name),
});
```

Live overload uses `onSegment` only (no offline `onProgress`) — see [audio-tagging-live.md](audio-tagging-live.md#js-events).

### `assertAudioTaggingCustomConfig(customConfig)`

```ts
function assertAudioTaggingCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertAudioTaggingCustomConfig } from 'react-native-sherpa-onnx/audio-tagging';
assertAudioTaggingCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `AUDIO_TAGGING_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

## Types

### Core audio-tagging types (`react-native-sherpa-onnx/audio-tagging`)

| Type | Description |
| --- | --- |
| `AudioTaggingModelType` | `AudioTaggingConcreteModelType \| 'auto'` |
| `AudioTaggingConcreteModelType` | `'ced' \| 'zipformer'` |
| `AUDIO_TAGGING_MODEL_TYPES` | Readonly runtime list of every `AudioTaggingModelType` (`'auto'` last) |
| `AudioTaggingDetectOptions` | Options for `detectAudioTaggingModel` (`modelType?`, `assetName?`, `quantization?`) |
| `AudioTaggingDetectModelResult` | Return of `detectAudioTaggingModel()` |
| `AudioTaggingInitializeOptions` | Auto or custom init union for `createAudioTagging` |
| `AudioTaggingCustomConfig` | `{ model, labels }` `FileSource` paths for custom init |
| `AudioTaggingTagOptions` | Optional `topK`, segmentation, `onProgress`, `onSegment`, `targetSegmentBuffer`, `errorRecovery`, `signal` |
| `AudioTaggingEvent` | `{ name: string; index: number; prob: number }` |
| `AudioTaggingResult` | `{ events, primary?, audioDurationUs, elapsedMs, topK }` |
| `AudioTaggingSegmentEvent` | Per-span offline result: `{ segmentIndex, segmentCount, startUs, endUs, durationUs, result }` |
| `SegmentedAudioTaggingResult` | `{ segments, totalSegments, processingTimeMs }` |
| `AudioTaggingEngine` | `tag` (oneshot / segmented / live), `destroy` |
| `DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY` | Runtime constant — energy silence, `minSegmentMs: 1500` |
| `AudioTaggingErrorCode` | Offline/live error code object |
| `OrchestrationProgress` | Shared offline progress payload (`currentSegment`, `totalSegments`, `fraction`, `currentSegmentStartUs?`, `currentSegmentEndUs?`, …) |
| `OrchestrationErrorCode`, `isOrchestrationCancelledError` | Cancel error code (`ORCHESTRATION_CANCELLED`) and a guard for it |

For one-shot offline runs, `elapsedMs` measures native inference only. It excludes queueing, audio buffer access and result conversion.

Live-only types (`AudioTaggingLivePipelineOptions`, `AudioTaggingLiveSegmentEvent`, `AudioTaggingPipelineHandle`, `AUDIO_TAGGING_LIVE_MIN_SPAN_MS`): [audio-tagging-live.md](audio-tagging-live.md#types).

### Related buffer types

| Type | Description |
| --- | --- |
| `OfflineAudioBufferIdSource` | Offline audio ref or handle passed to `tag` |
| `OfflineSegmentBufferIdSource` | Optional `targetSegmentBuffer` for payload append |

See [audiobuffer-offline.md](audiobuffer-offline.md) · [segmentbuffer-offline.md](segmentbuffer-offline.md).

### Additional exported types

- `AudioTaggingAutoInitializeOptions`, `AudioTaggingCustomInitializeOptions`, `AudioTaggingInitializeOptionsShared` — Auto-detect, explicit-file, and common options for `createAudioTagging`.
- `AudioTaggingCustomPathKey` — File field names for explicit audio-tagging initialization.
- `OrchestrationCancelledError` — The `AbortError` recognized by `isOrchestrationCancelledError` with code `ORCHESTRATION_CANCELLED`.

## Error codes

| Error code | Explanation |
| --- | --- |
| `AUDIO_TAGGING_INVALID_ARGUMENT` | A blank `instanceId`, an init option that is not usable (wrong type, not whole, not finite, required custom paths missing), bad buffer kind / unsupported segmentation / missing required fields. |
| `AUDIO_TAGGING_INSTANCE_NOT_FOUND` | No usable engine for the `instanceId`: never initialized, destroyed natively, or its re-init failed. A method of an engine object after its own `destroy()` throws `AUDIO_TAGGING_DESTROYED` in JS instead (no native call). |
| `AUDIO_TAGGING_INSTANCE_BUSY` | An init of the same instance id already runs, or a running use of its engine (a tag run) did not end within the wait of a re-init; the engine is unchanged and still usable, try again later. A destroy is never busy. |
| `AUDIO_TAGGING_INIT_FAILED` | The model could not be found, detected (no kind) or loaded. `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `AUDIO_TAGGING_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `AUDIO_TAGGING_DESTROYED` | Call after `destroy()`. |
| `AUDIO_TAGGING_TAG_FAILED` | Offline or live tag path failed. |
| `AUDIO_TAGGING_BUFFER_NOT_FOUND` | Audio buffer id missing from the registry (native). |
| `AUDIO_TAGGING_BUFFER_EMPTY` | Offline audio has no samples (native). |
| `AUDIO_TAGGING_OUT_OF_MEMORY` | Offline compute ran out of memory (native). |
| `ORCHESTRATION_CANCELLED` | `signal` aborted; `name` is `'AbortError'`. |
| `SEGMENT_*` / `FILEIO_*` | Segment buffers / `FileSource` resolution (same as other offline features). |
| `AUDIO_TAGGING_DESTROY_FAILED` | The native release failed unexpectedly. On both platforms, a destroy that runs out of memory rejects with `AUDIO_TAGGING_OUT_OF_MEMORY`. |
| `AUDIO_TAGGING_DETECT_FAILED` | `detectAudioTaggingModel`: native model detection failed. |
| `AUDIO_TAGGING_FAILED` | Native tagging failed in a way no more specific code covers. |

## Use case examples

<details>
<summary>Oneshot top-K tags for a short clip</summary>

Tag an entire offline buffer in one call and log the ranked event labels.

```ts
import { createAudioTagging } from 'react-native-sherpa-onnx/audio-tagging';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

const tagger = await createAudioTagging({
  modelSource: { kind: 'fs', path: '/path/to/audio-tagging' },
  topK: 5,
});
const audio = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/scene.wav' });
const result = await tagger.tag(audio);
console.log(result.events); // [{ name, prob }, ...]

await releasePipelineAudioBuffer(audio);
await tagger.destroy();
```

</details>

<details>
<summary>Segmented tagging for long audio</summary>

Use auto segmentation so long recordings emit per-span tags via `onSegment` instead of one giant oneshot window.

```ts
await tagger.tag(audio, {
  topK: 5,
  segmentation: {
    mode: 'auto',
    policy: {
      evaluator: 'speech_energy_silence',
      silenceThresholdMs: 500,
      energyThresholdDb: -40,
      minSegmentMs: 1500,
      maxSegmentMs: 60_000,
    },
  },
  onSegment: (e) => console.log(e.segmentIndex, e.events),
});
```

</details>

<details>
<summary>Write tags into an optional segment buffer for a timeline UI</summary>

Pass `targetSegmentBuffer` so each tagged span is also stored as a segment row (`payload.source: 'audioTagging'`).

```ts
import { createEmptyOfflineSegmentBuffer, releasePipelineSegmentBuffer } from 'react-native-sherpa-onnx/segmentbuffer';

const segOut = await createEmptyOfflineSegmentBuffer({ sourceAudioBufferId: audio });
await tagger.tag(audio, {
  topK: 5,
  segmentation: { mode: 'auto', policy: { evaluator: 'continuous_frames', checkpointIntervalMs: 2000 } },
  targetSegmentBuffer: segOut,
});
await releasePipelineSegmentBuffer(segOut);
```

</details>

## Example app


| ![Audio tagging: offline batch mode with an initialized zipformer model](./images/example/audio_tagging_offline_1.png) | ![Audio tagging: topK choice and auto segmentation checkpoint interval](./images/example/audio_tagging_offline_2.png) | ![Audio tagging: oneshot result Whistling with top-K score bars](./images/example/audio_tagging_offline_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Audio tagging screen in offline batch mode — left: Offline batch selected with the model picker and the initialized model; middle: the topK choice and the auto segmentation settings; right: the loaded buffer with Play Buffer and Tag, and the oneshot result with its top-K scores.*


The monorepo example exposes **Audio tagging (offline)** (`example/src/screens/audio-tagging/AudioTaggingScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#audio-tagging-offline).

---

## See also

- [Audio tagging (live overload)](audio-tagging-live.md)
- [Keyword spotting (streaming)](kws-streaming.md) — wake phrases, not sound-event taxonomy
- [Spoken language identification (offline)](language-identification-offline.md)
- [Segmentation engine](segmentation-engine.md)
- [Pipeline audio buffers — offline](audiobuffer-offline.md)
- [Pipeline segment buffers — offline](segmentbuffer-offline.md)
- [Model detect](model-detect.md)
- [Download manager](download-manager.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer**. Full details: [native-diagnostics.md](./native-diagnostics.md).
