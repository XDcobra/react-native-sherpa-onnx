# Spoken language identification (offline)

## Introduction

On-device **spoken language identification** using **Whisper multilingual** models. Returns ISO 639-1 codes (e.g. `en`, `zh`, `de`). Use oneshot for short clips or segmented Auto mode for code-switching audio; continuous mic/file use is the [live overload](language-identification-live.md).

Import path: **`react-native-sherpa-onnx/language-identification`**.

## Quick start — oneshot

```ts
import {
  createLanguageId,
  detectLanguageIdModel,
} from 'react-native-sherpa-onnx/language-identification';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

const modelDir = {
  kind: 'fs' as const,
  path: '/absolute/path/to/whisper-multilingual-dir',
};

const det = await detectLanguageIdModel(modelDir, { modelType: 'auto' });
if (!det.success) throw new Error(det.error ?? 'Language ID detection failed');

const slid = await createLanguageId({
  modelSource: modelDir,
  quantization: det.quantization ?? 'auto',
  numThreads: 2,
});

try {
  const audio = await createOfflineAudioBufferFromFile({
    kind: 'fs',
    path: '/absolute/path/clip.wav',
  });
  const result = await slid.identify(audio);
  console.log(result.lang, result.audioDurationUs, result.elapsedMs);
  await releasePipelineAudioBuffer(audio);
} finally {
  await slid.destroy();
}
```

## Quick start — segmented (code-switching)

```ts
import { DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY } from 'react-native-sherpa-onnx/language-identification';

const result = await slid.identify(audio, {
  segmentation: {
    mode: 'auto',
    policy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY,
  },
  onProgress: (p) => console.log(`${p.currentSegment + 1}/${p.totalSegments}`),
  onSegment: (e) => console.log('#', e.segmentIndex, e.lang),
  onLanguageChanged: (e) => console.log(e.previousLang, '→', e.currentLang),
});

console.log(result.dominantLanguage, result.distribution, result.switches.length);
```

Acoustic SLID is **inter-sentential** (segment-level). Word-level switching belongs to STT decoders.

Optional empty `targetSegmentBuffer` attaches `LanguageIdSpeechSegmentPayload` for downstream pipelines (e.g. Audio → VAD → Language ID → STT).

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`OfflineAudioBuffer`](audiobuffer-offline.md) | Short clip (oneshot) or long-form (segmented) |
| **Segments out (optional)** | [`OfflineSegmentBuffer`](segmentbuffer-offline.md) | `payload.source: 'languageId'`, `lang` |
| **Return** | oneshot / `SegmentedLanguageIdResult` | Oneshot: `{ lang, audioDurationUs, elapsedMs }`; segmented: dominant language, distribution, switches, segments |
| **Engine** | `LanguageIdEngine` via `createLanguageId` | `identify` oneshot / segmented; `labelOfflineSegments` |

## Segmentation (Optional)

Long or code-switching audio in one `identify` call sees only the dominant language. Auto mode splits the audio buffer into utterance-level spans, identifies each independently, and returns per-segment language tags plus switch points — essential for multilingual content.

**Modes:** `'off'` (default — whole clip in one pass) | `'auto'` (policy-driven spans). `'manual'` is not supported.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `speech_energy_silence` | ✅ **Default** | `DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY` (`minSegmentMs: 1500`) |
| `speech_vad_model` | ✅ | Model-based speech cuts; pass VAD pack via policy `modelPath` |
| `speech_pyannote_segmentation` | ✅ | Pyannote speaker/speech segmentation; pass model via policy `modelPath` |
| `continuous_frames` | ❌ | Streaming-only; rejected for offline segmentation |

```ts
const result = await slid.identify(audio, {
  segmentation: {
    mode: 'auto',
    // policy defaults to DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY
  },
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Live path: [language-identification-live.md](language-identification-live.md#segmentation-mandatory).

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `whisper` | `encoder` + `decoder` ONNX (same layout as STT Whisper) | `encoder`, `decoder` |

Validate category: **`languageId`**. Overview: [README — Spoken Language Identification](../README.md#supported-model-types) · detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.LanguageId`).

## API reference

### `detectLanguageIdModel(source, options?)`

File-based detection **without** initializing the engine. Prefer before `createLanguageId` to confirm pack layout and quantization. Unified detection: [model-detect.md](model-detect.md).

Packs require `model_type == "whisper"` and `is_multilingual == 1` metadata. Same layout as STT Whisper (encoder + decoder ONNX).

```ts
function detectLanguageIdModel(
  source: FileSource,
  options?: LanguageIdDetectOptions
): Promise<LanguageIdDetectModelResult>;
```

```ts
const det = await detectLanguageIdModel(
  { kind: 'fs', path: '/path/to/whisper-multilingual' },
  { modelType: 'auto' }
);
if (!det.success) throw new Error(det.error ?? 'Language ID detection failed');
```

### `createLanguageId(options)`

Creates a `LanguageIdEngine`. Init via `modelSource` (auto-detect) or `customConfig` (`{ encoder, decoder }` `FileSource` paths). Shared tuning: `quantization`, `numThreads`, `provider`, `tailPaddings`, `debug`.

```ts
function createLanguageId(
  options: LanguageIdInitializeOptions
): Promise<LanguageIdEngine>;
```

```ts
const slid = await createLanguageId({
  modelSource: { kind: 'fs', path: '/path/to/whisper-multilingual' },
  quantization: 'auto',
  numThreads: 2,
});
```

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `tailPaddings` | whole number, default -1 (the engine's own default; below -1 = default) |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |

An option value that is not usable rejects with `LANGUAGE_ID_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, or a value of the wrong type; so does a custom init with `customConfig` paths missing. The native init detects the model of `modelSource` itself (one call), and `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `LANGUAGE_ID_INIT_FAILED`, `LANGUAGE_ID_PROVIDER_FAILED` or `LANGUAGE_ID_OUT_OF_MEMORY`.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `LANGUAGE_ID_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `LANGUAGE_ID_INSTANCE_BUSY`. Offline and live use of one engine are one registry.

**Re-init and destroy while a run is going on.** An identify or label run has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A re-init waits for it, a destroy does not ([engine lifecycle](engine-lifecycle.md#destroy)).

### `slid.identify(audio, options?)` — oneshot

Whole-clip offline Whisper SLID (≤ ~30 s; longer clips are truncated). Omit `segmentation` or set `mode: 'off'`. Does **not** emit `onProgress` / `onSegment`.

```ts
identify(
  audio: OfflineAudioBufferIdSource,
  options?: LanguageIdOptions & { segmentation?: { mode?: 'off' } }
): Promise<LanguageIdResult>;
```

```ts
const result = await slid.identify(audio);
console.log(result.lang, result.elapsedMs);
```

### `slid.identify(audio, options)` — segmented

`mode: 'auto'` + policy. Duration-weighted `distribution` / `switches`. Optional `onProgress` / `onSegment` / `onLanguageChanged` / `targetSegmentBuffer`.

```ts
identify(
  audio: OfflineAudioBufferIdSource,
  options: LanguageIdOptions & {
    segmentation: { mode: 'auto'; policy?: SegmentationPolicy };
  }
): Promise<SegmentedLanguageIdResult>;
```

```ts
const result = await slid.identify(audio, {
  segmentation: { mode: 'auto', policy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY },
  onSegment: (e) => console.log(e.segmentIndex, e.lang),
});
```

**Cancel.** Pass an `AbortSignal` as `signal` (segmented `identify`, oneshot `identify` and `labelOfflineSegments`). It is checked before the call starts and before each segment. A segment that is already running in native code finishes first; in oneshot mode only an abort before the start has an effect. On abort the promise rejects with an error whose `name` is `'AbortError'` and `code` is `'ORCHESTRATION_CANCELLED'` (check with `isOrchestrationCancelledError`), the SDK releases its temporary segment buffers and `targetSegmentBuffer` / `segmentsOut` stays empty. No callback follows the rejection. If the signal aborts while the last segment runs, the call still resolves.

Without callbacks, segmented calls label all spans in one native pass. A call with a `signal` runs span by span instead, so it can stop between spans.

```ts
const controller = new AbortController();
const run = slid.identify(audio, {
  segmentation: { mode: 'auto' },
  signal: controller.signal,
});
// elsewhere: controller.abort();
```

Live overload `identify(liveAudio, liveText, options)`: [language-identification-live.md](language-identification-live.md).

### `slid.labelOfflineSegments(audioIn, segmentsIn, segmentsOut, options?)`

Annotate existing speech segments with language labels without re-running segmentation. Reads spans from `segmentsIn`, evaluates each with Whisper SLID, writes `{ source: 'languageId', lang }` payloads to `segmentsOut`. Does not mutate `segmentsIn`.

```ts
labelOfflineSegments(
  audioIn: OfflineAudioBufferIdSource,
  segmentsIn: OfflineSegmentBufferIdSource,
  segmentsOut: OfflineSegmentBufferIdSource,
  options?: LanguageIdLabelOptions
): Promise<LanguageIdLabelResult>;
```

```ts
const labeled = await slid.labelOfflineSegments(audioIn, segmentsIn, segmentsOut, {
  onSegment: (e) => console.log(e.lang),
  onLanguageChanged: (e) => console.log(e.previousLang, '→', e.currentLang),
});
console.log(labeled.labeledCount, labeled.dominantLanguage);
```

### `slid.destroy()`

Releases the native instance. A destroy never waits and is never busy: the id is gone at once (a native call on it rejects with `LANGUAGE_ID_INSTANCE_NOT_FOUND`; a method of the destroyed engine object throws `LANGUAGE_ID_DESTROYED` in JS), the live pipeline of the engine ends as `stopped`, an identify that is already running finishes on its engine, and the engine is released when the last such run ends. Destroying an unknown id resolves.

```ts
destroy(): Promise<void>;
```

```ts
await slid.destroy();
```

## Speech payload (`source: 'languageId'`)

When you pass `targetSegmentBuffer` (or use `labelOfflineSegments`), each identified span is appended as `kind: 'speech'` with this payload. Downstream code can filter on `payload.source === 'languageId'` without re-running identification.

```ts
{ source: 'languageId'; lang: string }
```

See [segmentbuffer-offline.md](segmentbuffer-offline.md).

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| File decode path | `OfflineAudioBuffer` (`off_*`) | Clip via `createOfflineAudioBufferFromFile(...)`. |
| Sample ingestion path | `OfflineAudioBuffer` (`off_*`) | App-owned PCM via `createOfflineAudioBufferFromSamples(...)`. |
| Existing speech spans | `OfflineSegmentBuffer` (`seg_off_*`) | For `labelOfflineSegments` (PCM still required). |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Oneshot / segmented result | `LanguageIdResult` / `SegmentedLanguageIdResult` | Dominant lang, distribution, switches. |
| Optional segment timeline | `OfflineSegmentBuffer` (`seg_off_*`) | `targetSegmentBuffer` / `labelOfflineSegments` with `payload.source: 'languageId'`. |
| Live overload | `LiveAudioBuffer` → `LiveTextBuffer` | Same engine: [language-identification-live.md](language-identification-live.md). |

```mermaid
flowchart LR
  A[OfflineAudioBuffer] --> B["createLanguageId().identify"]
  B --> C[LanguageIdResult]
  B --> D[Optional OfflineSegmentBuffer]
```

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `OrchestrationProgress` | start of each offline segment step | segmented / `labelOfflineSegments` only; oneshot: none |
| `onSegment` | `LanguageIdSegmentEvent` | after each committed span is identified | feature callback — already includes `lang` / ranges (no buffer pull); order: progress → identify → `onSegment` → optional segment append (`labelOfflineSegments`: append → `onSegment`) |
| `onLanguageChanged` | `LanguageChangedEvent` | predicted `lang` differs from previous non-empty language | includes first span (`previousLang: null`); same list as result `switches` |

Shapes: [Types](#types).

```ts
await slid.identify(audio, {
  segmentation: { mode: 'auto', policy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY },
  onProgress: (p) => console.log(p.currentSegment, p.totalSegments),
  // feature callback — already includes lang (no pull):
  onSegment: (e) => console.log(e.segmentIndex, e.lang, e.durationUs),
  onLanguageChanged: (e) => console.log(e.previousLang ?? '—', '→', e.currentLang),
});
```

Live overload uses `onSegment` / `onLanguageChanged` only (no offline `onProgress`) — see [language-identification-live.md](language-identification-live.md#js-events).

### `assertLanguageIdCustomConfig(customConfig)`

```ts
function assertLanguageIdCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertLanguageIdCustomConfig } from 'react-native-sherpa-onnx/language-identification';
assertLanguageIdCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `LANGUAGE_ID_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

## Types

### Core language-identification types (`react-native-sherpa-onnx/language-identification`)

| Type | Description |
| --- | --- |
| `LanguageIdModelType` | `LanguageIdConcreteModelType \| 'auto'` |
| `LanguageIdConcreteModelType` | `'whisper'` |
| `LANGUAGE_ID_MODEL_TYPES` | Readonly runtime list of every `LanguageIdModelType` (`'auto'` last) |
| `LanguageIdDetectOptions` | Options for `detectLanguageIdModel` (`modelType?`, `assetName?`, `quantization?`) |
| `LanguageIdDetectModelResult` | Return of `detectLanguageIdModel()` |
| `LanguageIdInitializeOptions` | Init options for `createLanguageId` (`modelSource`, `customConfig`, `quantization`, `numThreads`, …) |
| `LanguageIdCustomConfig` | `{ encoder, decoder }` `FileSource` paths for custom init |
| `LanguageIdOptions` | Optional `segmentation`, `onProgress`, `onSegment`, `onLanguageChanged`, `targetSegmentBuffer`, `signal` |
| `LanguageIdResult` | `{ lang, audioDurationUs, elapsedMs }` |
| `SegmentedLanguageIdResult` | `{ dominantLanguage, distribution, switches, segments, totalSegments, processingTimeMs }` |
| `LanguageIdSegmentEntry` | Per-segment detail: `segmentIndex`, `startUs`, `endUs`, `durationUs`, `lang` |
| `LanguageSwitchEntry` | `{ timestamp, from, to, segmentIndex }` |
| `LanguageIdSegmentEvent` | Per-span callback event (`segmentIndex`, ranges, `lang`) |
| `LanguageChangedEvent` | Language transition (`previousLang`, `currentLang`, `timestamp`, `segmentIndex`) |
| `LanguageIdLabelOptions` | Options for `labelOfflineSegments` (`onProgress`, `onSegment`, `onLanguageChanged`, `signal`) |
| `LanguageIdLabelResult` | `{ labeledCount, dominantLanguage, distribution, switches }` |
| `LanguageIdEngine` | `identify` (oneshot / segmented / live), `labelOfflineSegments`, `destroy` |
| `DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY` | Runtime constant — energy silence, `minSegmentMs: 1500` |
| `LanguageIdErrorCode` | Offline/live error code object |
| `OrchestrationProgress` | Shared offline progress payload (`currentSegment`, `totalSegments`, `fraction`, …) |
| `OrchestrationErrorCode`, `isOrchestrationCancelledError` | Cancel error code (`ORCHESTRATION_CANCELLED`) and a guard for it |

For one-shot offline runs, `elapsedMs` measures native inference only. It excludes queueing, audio buffer access and result conversion.

Live-only types (`LanguageIdLivePipelineOptions`, `LanguageIdPipelineHandle`, `StreamingPipelineCompletion`, `StreamingPipelineStatus`): [language-identification-live.md](language-identification-live.md#types).

### Related buffer types

| Type | Description |
| --- | --- |
| `OfflineAudioBufferIdSource` | Offline audio ref or handle passed to `identify` |
| `OfflineSegmentBufferIdSource` | Offline segment buffer for `targetSegmentBuffer` / `labelOfflineSegments` |

See [audiobuffer-offline.md](audiobuffer-offline.md) · [segmentbuffer-offline.md](segmentbuffer-offline.md).

### Additional exported types

- `LanguageIdCustomPathKey` — File field names for an explicit language-ID model configuration.
- `ModelDetectResultBase` — Common metadata fields shared by model detection results.
- `OrchestrationCancelledError` — The `AbortError` recognized by `isOrchestrationCancelledError` with code `ORCHESTRATION_CANCELLED`.

## Error codes

| Error code | Explanation |
| --- | --- |
| `LANGUAGE_ID_INVALID_ARGUMENT` | A blank `instanceId`, an init option that is not usable (wrong type, not whole, not finite, required custom paths missing), bad buffer kind / missing required fields. |
| `LANGUAGE_ID_INSTANCE_NOT_FOUND` | No usable engine for the `instanceId`: never initialized, destroyed natively, or its re-init failed. A method of an engine object after its own `destroy()` throws `LANGUAGE_ID_DESTROYED` in JS instead (no native call). |
| `LANGUAGE_ID_INSTANCE_BUSY` | An init of the same instance id already runs, or a running use of its engine (an identify) did not end within the wait of a re-init; the engine is unchanged and still usable, try again later. A destroy is never busy. |
| `LANGUAGE_ID_BUFFER_NOT_FOUND` | Audio buffer id missing from the registry. |
| `LANGUAGE_ID_BUFFER_KIND_MISMATCH` | The id names a buffer that is not an offline audio buffer (a live, text or segment buffer). `error.userInfo` names it: `bufferId`, `bufferRole`, `bufferKind` (the kind it is). |
| `LANGUAGE_ID_AUDIO_BUFFER_EMPTY` | Offline audio has no samples. |
| `LANGUAGE_ID_INIT_FAILED` | The model could not be found, detected or loaded. `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `LANGUAGE_ID_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `LANGUAGE_ID_OUT_OF_MEMORY` | A native allocation failed (`std::bad_alloc`) while loading the model or identifying. The message keeps the native text. |
| `LANGUAGE_ID_IDENTIFY_FAILED` | Identify / label path failed. |
| `LANGUAGE_ID_DESTROYED` | Call after `destroy()`. |
| `ORCHESTRATION_CANCELLED` | `signal` aborted; `name` is `'AbortError'`. |
| `SEGMENT_INVALID_STATE` | `segmentsOut` already holds segments; checked before the run, the same on both platforms. |
| `SEGMENT_*` / `FILEIO_*` | Segment buffers / `FileSource` resolution (same as other offline features). |
| `LANGUAGE_ID_DESTROY_FAILED` | The native release failed unexpectedly. On both platforms, a destroy that runs out of memory rejects with `LANGUAGE_ID_OUT_OF_MEMORY`. |
| `LANGUAGE_ID_DETECT_FAILED` | `detectLanguageIdModel`: native model detection failed. |
| `LANGUAGE_ID_FAILED` | Native identification failed in a way no more specific code covers. |

## Use case examples

<details>
<summary>Identify the language of a whole clip</summary>

Run oneshot language ID on an offline audio buffer and read the top language + scores.

```ts
import { createLanguageId } from 'react-native-sherpa-onnx/language-identification';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';

const slid = await createLanguageId({
  modelSource: { kind: 'fs', path: '/path/to/whisper-slid' },
});
const audio = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/clip.wav' });
const result = await slid.identify(audio);
console.log(result.language, result.scores);

await releasePipelineAudioBuffer(audio);
await slid.destroy();
```

</details>

<details>
<summary>Segmented identify for code-switched audio</summary>

Auto-segment long/mixed speech so each committed span gets its own language label instead of one clip-level guess.

```ts
await slid.identify(audio, {
  segmentation: {
    mode: 'auto',
    policy: {
      evaluator: 'speech_energy_silence',
      silenceThresholdMs: 500,
      energyThresholdDb: -40,
      minSegmentMs: 1000,
      maxSegmentMs: 60_000,
    },
  },
  onSegment: (e) => console.log(e.segmentIndex, e.language, e.scores),
});
```

</details>

<details>
<summary>Gate downstream work on confidence</summary>

Only hand the clip to STT/TTS when the top language score clears a threshold.

```ts
const result = await slid.identify(audio);
const top = result.scores?.[0];
if (top && top.score >= 0.6) {
  console.log('accept language', result.language);
} else {
  console.log('low confidence — ask user or skip');
}
```

</details>

## Example app


| ![Language ID: offline batch mode with an initialized Whisper Tiny model](./images/example/language_identification_offline_1.png) | ![Language ID: auto segmentation with the VAD model evaluator settings](./images/example/language_identification_offline_2.png) | ![Language ID: segmented result with dominant language, distribution and switches](./images/example/language_identification_offline_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Spoken language identification screen in offline batch mode — left: Offline batch selected with the Whisper Tiny model initialized; middle: the auto segmentation settings with the VAD model evaluator; right: the segmented result with the dominant language, the distribution, the language switches and the segments.*


The monorepo example exposes **Spoken language identification (offline)** (`example/src/screens/language-identification/LanguageIdentificationScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#spoken-language-identification-offline).

---

## See also

- [Spoken language identification (live overload)](language-identification-live.md)
- [STT offline — Whisper](stt-offline.md)
- [Segmentation engine](segmentation-engine.md)
- [Pipeline audio buffers — offline](audiobuffer-offline.md)
- [Pipeline segment buffers — offline](segmentbuffer-offline.md)
- [Model detect](model-detect.md)
- [Download manager](download-manager.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer**. Full details: [native-diagnostics.md](./native-diagnostics.md).
