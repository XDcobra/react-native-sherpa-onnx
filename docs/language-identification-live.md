# Spoken language identification (live overload)

> **Live overload** — not a streaming SLID model.
>
> Live audio is sliced by a mandatory speech segmentation policy; each committed utterance is identified natively with the same offline Whisper multilingual weights. There is no separate online/streaming spoken-language-ID model in sherpa-onnx.

## Introduction

On-device **language tagging** over a live mic or file stream. Each committed utterance writes the ISO language code to a live text buffer and can optionally append labeled speech segments.

Import path: **`react-native-sherpa-onnx/language-identification`**.

Factory / detect / models: [language-identification-offline.md](language-identification-offline.md#api-reference).

## Quick start

```ts
import {
  createEmptyLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import {
  DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY,
} from 'react-native-sherpa-onnx/language-identification';

// Assume `slid` from createLanguageId (see offline doc).

const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const textOut = await createEmptyLiveTextBuffer();

const pipeline = await slid.identify(audioIn, textOut, {
  segmentation: { mode: 'auto', policy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY },
  onSegment: (e) => console.log('#', e.segmentIndex, e.lang, e.durationUs),
  onLanguageChanged: (e) => console.log(e.previousLang, '→', e.currentLang),
});

await startMicToLiveAudioBuffer(audioIn);
// … speak …
await stopMicToLiveAudioBuffer();
await finalizeLiveAudioBuffer(audioIn);
const completion = await pipeline.completed;
console.log(completion.reason);

await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

`finalizeLiveAudioBuffer(audioIn)` drains remaining spans and resolves `completed`. Prefer that over an early `stop()` when the session ends naturally.

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`LiveAudioBuffer`](audiobuffer-streaming.md) | Mic / file ingest (offline path uses `OfflineAudioBuffer`) |
| **Text out** | [`LiveTextBuffer`](textbuffer-streaming.md) | Required on live — committed language tags |
| **Segments out (optional)** | [`LiveSegmentBuffer`](segmentbuffer-streaming.md) | Live `targetSegmentBuffer`; offline uses offline segment buffer |
| **Return** | `LanguageIdPipelineHandle` | Offline returns result objects instead |
| **Engine** | Same `LanguageIdEngine` as offline | `identify(liveAudio, liveText, options)` |
| **Pipeline handle** | `LanguageIdPipelineHandle` | `stop` / `flush` / `reset` / `getStatus` / `completed` |

Mixed live/offline arguments throw `LANGUAGE_ID_INVALID_ARGUMENT`.

## Segmentation (Mandatory)

Live spoken language identification must cut the incoming audio stream into committed utterance spans before each offline Whisper identification step. `options.segmentation.policy` is **required** (`PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` if missing or `mode !== 'auto'`). SLID attaches the engine — you do **not** pass a pre-built VAD segment from the app.

**Modes:** `'auto'` only (policy required). `'off'` / `'manual'` are not supported on the live path.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `speech_energy_silence` | ✅ **Recommended** | Pass `DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY` (`minSegmentMs: 1500`) explicitly |
| `speech_vad_model` | ✅ | Model-based speech cuts; pass VAD pack via policy `modelPath` |
| `continuous_frames` | ❌ | Fixed windows are a poor fit for utterance-level language ID |
| `speech_pyannote_segmentation` | ❌ | Not in SLID live `supportedEvaluators` |

```ts
const pipeline = await slid.identify(audioIn, textOut, {
  segmentation: {
    mode: 'auto',
    policy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY,
  },
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Offline Auto: [language-identification-offline.md](language-identification-offline.md#segmentation-optional).

## Models

Same packs as [language-identification-offline.md#models](language-identification-offline.md#models).

## Pipeline handle

Same control surface as other streaming / live-overload features ([streaming-pipelines-overview.md](streaming-pipelines-overview.md)):

| Method | Behavior |
| --- | --- |
| `stop()` | Stop identify, flush remaining committed spans, resolve `completed` with `reason: 'stopped'`. |
| `flush()` | Identify **already-committed** spans. Open tail emits on `stop` / input finalize. |
| `reset()` | Clears progress counters while the pipeline remains running. |
| `getStatus()` | `{ pipelineId, isRunning, chunksProcessed, unitsRead, unitsWritten, error }` |
| `completed` | Resolves on graceful finalize (`completed`), `stop()` (`stopped`), or when an output buffer is finalized while the pipeline runs (`outputFinalized`). A second live start on the same engine stops the running pipeline (`reason: 'stopped'`) and then starts. Rejects on fatal errors with the module code of the failure (`PIPELINE_FAILED` only when native sends no code). |

## API reference

Factory, detection, and model init are the same as offline — see [language-identification-offline.md](language-identification-offline.md#api-reference).

### `slid.identify(audioIn, textOut, options)`

Starts a live overload pipeline: identifies each committed audio span with offline Whisper weights, commits the ISO language code to `textOut`, and returns a pipeline handle.

```ts
identify(
  audioIn: LiveAudioBufferIdSource,
  textOut: LiveTextBufferIdSource,
  options: LanguageIdLivePipelineOptions
): Promise<LanguageIdPipelineHandle>;
```

**Constraints:** both buffers must be live; `segmentation.policy` required (`speech_energy_silence` or `speech_vad_model`).

```ts
const pipeline = await slid.identify(audioIn, textOut, {
  segmentation: { mode: 'auto', policy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY },
  onSegment: (e) => console.log(e.segmentIndex, e.lang),
  onLanguageChanged: (e) => console.log(e.previousLang, '→', e.currentLang),
});
```

## Optional `targetSegmentBuffer`

Pass a **live** segment buffer (`seg_live_*`) to append the same payload as offline (`payload: { source: 'languageId', lang }` ). Offline `targetSegmentBuffer` ids are rejected (`LANGUAGE_ID_INVALID_ARGUMENT`).

## Speech payload (`source: 'languageId'`)

Same contract as offline — each identified span appended to `targetSegmentBuffer` is `kind: 'speech'` with `{ source: 'languageId', lang }`. Full shape: [language-identification-offline.md#speech-payload-source-languageid](language-identification-offline.md#speech-payload-source-languageid).

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Mic / file ingest | `LiveAudioBuffer` (`live_*`) | Mandatory Auto segmentation on the live path. |
| Offline Whisper SLID pack | Same engine | Factory/detect: [language-identification-offline.md](language-identification-offline.md). |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Live text HUD | `LiveTextBuffer` (`txt_live_*`) | ISO language code per committed span. |
| Optional segment timeline | `LiveSegmentBuffer` (`seg_live_*`) | `targetSegmentBuffer` with `payload.source: 'languageId'`. |

```mermaid
flowchart LR
  A[LiveAudioBuffer] --> B["identify live overload"]
  B --> C[LiveTextBuffer]
  B --> D[Optional LiveSegmentBuffer]
```

Shared lifecycle: [streaming-pipelines-overview.md](streaming-pipelines-overview.md).

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onSegment` | `LanguageIdSegmentEvent` | after each committed span is identified | feature callback — already includes `lang` / ranges (no buffer pull) |
| `onLanguageChanged` | `LanguageChangedEvent` | predicted `lang` differs from previous non-empty language | includes first span (`previousLang: null`) |

`identify(..., { onSegment })` is the usual product path. Raw `LiveTextBuffer` observation on `textOut` is **notify + pull** (`readLiveTextSegment`). Canonical detail: [textbuffer-streaming — Committed text segments](textbuffer-streaming.md#committed-text-segments-onsegment-no-polling).

Shapes: [Types](#types) · offline result fields: [language-identification-offline.md](language-identification-offline.md#types).

```ts
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
} from 'react-native-sherpa-onnx/textbuffer';

const textOut = await createEmptyLiveTextBuffer({
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`textOut #${e.segmentIndex}`, `total=${e.totalSegments}`);

    // only when you need richness (lang label / meta on the buffer):
    const seg = await readLiveTextSegment(e, { includeMeta: true });
    console.log(seg?.text, seg?.meta);
  },
});

await slid.identify(audioIn, textOut, {
  segmentation: { mode: 'auto', policy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY },
  // feature callback — already includes lang (no pull):
  onSegment: (e) => console.log(e.segmentIndex, e.lang),
  onLanguageChanged: (e) => console.log(e.previousLang, '→', e.currentLang),
});
```

## Types

### Live-only language-identification types (`react-native-sherpa-onnx/language-identification`)

| Type | Description |
| --- | --- |
| `LanguageIdLivePipelineOptions` | Mandatory `segmentation.policy`; optional `onSegment`, `onLanguageChanged`, `targetSegmentBuffer` |
| `LanguageIdPipelineHandle` | Extends `StreamingPipelineHandle` — live run control surface |
| `StreamingPipelineCompletion` | `{ reason: 'completed' \| 'outputFinalized' \| 'stopped' }` from `completed` |
| `StreamingPipelineStatus` | Snapshot from `getStatus()` |

Engine, detect, and offline result types: [language-identification-offline.md](language-identification-offline.md#types).

## Error codes

- Import `LanguageIdErrorCode` as a type from `react-native-sherpa-onnx/language-identification` for the corresponding code strings.

| Code / token | Typical reason |
| --- | --- |
| `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` | Missing `segmentation` / `policy`, or `mode !== 'auto'`. Also when `attachedSegmentationEngineId` or `segmentLiveBufferId` is missing. |
| `LANGUAGE_ID_INVALID_ARGUMENT` | Non-live audio/text (or bad options), or a blank `instanceId`. |
| `LANGUAGE_ID_INSTANCE_NOT_FOUND` | No usable engine for the instance: destroyed, or its re-init failed (also when that happens while the pipeline starts). A live pipeline whose engine is destroyed or re-initialized ends quietly with completion reason `stopped`. A method of an engine object after its own `destroy()` throws `LANGUAGE_ID_DESTROYED` in JS instead (no native call). |
| `LANGUAGE_ID_BUFFER_NOT_FOUND` | A live audio, text or segment buffer id is unknown or released. |
| `LANGUAGE_ID_BUFFER_KIND_MISMATCH` | A buffer is not the required kind. |
| `LANGUAGE_ID_BUFFER_NOT_RECORDING` | The live audio input, live text output or target segment output is not recording. |
| `LANGUAGE_ID_PIPELINE_ALREADY_RUNNING` | A running pipeline of this engine did not stop in time to be replaced (the new start does not run). |
| `SEGMENTATION_BUFFER_NOT_RECORDING` | With `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches. |
| `AUDIO_BUFFER_INVALIDATED` | The live audio buffer passed as input was moved into an offline buffer and is no longer valid when the pipeline starts; the start rejects and nothing runs (the buffer is reported as moved, not as not found). `completed` rejects with it too when the input is released while it still records (the pipeline ends instead of waiting). |
| `LANGUAGE_ID_IDENTIFY_FAILED` | Live start / identify path failed. |
| `PIPELINE_FAILED` | Fallback `code` of `completed` for a fatal error when native sends no module code. |
| `LANGUAGE_ID_*` / `SEGMENT_*` | Same codes as [offline SLID](language-identification-offline.md#error-codes). |

## Use case examples

<details>
<summary>Live language commits while audio is still being captured</summary>

`onSegment` / `onLanguageChanged` update as speech spans commit — useful for code-switch UIs that must not wait for the whole recording.

```ts
import {
  createLanguageId,
  DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY,
} from 'react-native-sherpa-onnx/language-identification';
import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { createEmptyLiveTextBuffer, releasePipelineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';

const slid = await createLanguageId({
  modelSource: { kind: 'fs', path: '/path/to/whisper-slid' },
});
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const textOut = await createEmptyLiveTextBuffer({ maxSegments: 256 });

const pipeline = await slid.identify(audioIn, textOut, {
  segmentation: { mode: 'auto', policy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY },
  // feature callback — already includes lang (no pull):
  onSegment: (e) => console.log('lang segment', e.segmentIndex, e.lang),
  onLanguageChanged: (e) => console.log('now', e.currentLang),
});
const mic = await startMicToLiveAudioBuffer(audioIn);

await new Promise((r) => setTimeout(r, 25_000));
await mic.stop();
await finalizeLiveAudioBuffer(audioIn);
await pipeline.completed;

await slid.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>File ingest then settle the pipeline</summary>

Start identify, ingest the file, and only then finalize + await — language labels can appear during ingest.

```ts
import {
  createLanguageId,
  DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY,
} from 'react-native-sherpa-onnx/language-identification';
import {
  createEmptyLiveAudioBuffer,
  ingestFileToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { createEmptyLiveTextBuffer, releasePipelineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';

const slid = await createLanguageId({ modelSource: { kind: 'fs', path: '/path/to/slid' } });
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const textOut = await createEmptyLiveTextBuffer({ maxSegments: 256 });

const pipeline = await slid.identify(audioIn, textOut, {
  segmentation: { mode: 'auto', policy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY },
});
const ingest = await ingestFileToLiveAudioBuffer(audioIn, { kind: 'fs', path: '/path/to/mixed.wav' });
await ingest.done;
await finalizeLiveAudioBuffer(audioIn);
await pipeline.completed;

await slid.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>Mirror commits into an optional `targetSegmentBuffer`</summary>

Pass a live segment buffer so each language commit is also mirrored as a segment row for timeline UIs, while text output stays available for labels.

```ts
import { createEmptyLiveSegmentBuffer, releasePipelineSegmentBuffer } from 'react-native-sherpa-onnx/segmentbuffer';

const segOut = await createEmptyLiveSegmentBuffer({ sourceAudioBufferId: audioIn, spooling: { mode: 'on' } });
const pipeline = await slid.identify(audioIn, textOut, {
  segmentation: { mode: 'auto', policy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY },
  targetSegmentBuffer: segOut,
  // feature callback — already includes lang (no pull):
  onSegment: (e) => console.log(e.segmentIndex, e.lang),
});
// ... feed audio, then finalize / await as usual ...
await releasePipelineSegmentBuffer(segOut);
```

</details>

## Example app


| ![Language ID: live overload mode with an initialized Whisper Tiny model](./images/example/language_identification_live_1.png) | ![Language ID: auto segmentation with the VAD model evaluator settings](./images/example/language_identification_live_2.png) | ![Language ID: current language ZH and per-segment language list](./images/example/language_identification_live_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Spoken language identification screen in live overload mode — left: Live overload selected with the Whisper Tiny model initialized; middle: the required auto segmentation with the VAD model evaluator; right: the sample audio list, the current language and the detected language of each live segment with Start live ID.*


The monorepo example exposes **Spoken language identification (live overload)** (`example/src/screens/language-identification/LanguageIdentificationScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#spoken-language-identification-live-overload).

---

## See also

- [Spoken language identification (offline)](language-identification-offline.md)
- [Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)
- [Segmentation engine](segmentation-engine.md)
- [Pipeline audio buffers — streaming](audiobuffer-streaming.md)
- [Pipeline text buffers — live](textbuffer-streaming.md)
- [Speaker Identification (live overload)](speaker-identification-live.md) — same live-overload pattern

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer**. Full details: [native-diagnostics.md](./native-diagnostics.md).
