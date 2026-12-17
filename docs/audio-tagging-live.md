# Audio tagging (live overload)

> **Live overload** — not a streaming audio-tagging model.
>
> Live audio is sliced by a mandatory speech segmentation policy; each committed span is tagged natively with the same offline CED/Zipformer weights. There is no separate online/streaming audio tagger in sherpa-onnx.

## Introduction

On-device **sound-event tagging** over a live mic or file stream. Each committed span writes the primary event name (and top-K meta) to a live text buffer and can optionally append labeled speech segments.

Import path: **`react-native-sherpa-onnx/audio-tagging`**.

Factory / detect / models: [audio-tagging-offline.md](audio-tagging-offline.md#api-reference).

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
  DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY,
} from 'react-native-sherpa-onnx/audio-tagging';

// Assume `tagger` from createAudioTagging (see offline doc).

const audioIn = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  channelCount: 1,
});
const textOut = await createEmptyLiveTextBuffer();

const pipeline = await tagger.tag(audioIn, textOut, {
  topK: 5,
  segmentation: {
    mode: 'auto',
    policy: DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY,
    // Or continuous_frames with checkpointIntervalMs >= 1500
  },
  onSegment: (e) =>
    console.log(e.segmentIndex, e.result.primary?.name, e.durationUs),
});

await startMicToLiveAudioBuffer(audioIn);
// … capture …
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
| **Text out** | [`LiveTextBuffer`](textbuffer-streaming.md) | Required on live — committed primary event names |
| **Segments out (optional)** | [`LiveSegmentBuffer`](segmentbuffer-streaming.md) | Live `targetSegmentBuffer`; offline uses offline segment buffer |
| **Return** | `AudioTaggingPipelineHandle` | Offline returns result objects instead |
| **Engine** | Same `AudioTaggingEngine` as offline | `tag(liveAudio, liveText, options)` |
| **Pipeline handle** | `AudioTaggingPipelineHandle` | `stop` / `flush` / `reset` / `getStatus` / `completed` |

Mixed live/offline arguments throw `AUDIO_TAGGING_INVALID_ARGUMENT`.

## Segmentation (Mandatory)

Live audio tagging must cut the incoming audio stream into committed spans before each offline tagging step. `options.segmentation.policy` is **required** (`PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` if missing or `mode !== 'auto'`). Audio tagging attaches the engine — you do **not** pass a pre-built VAD segment from the app.

**Modes:** `'auto'` only (policy required). `'off'` / `'manual'` are not supported on the live path.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `speech_energy_silence` | ✅ **Recommended** | Pass `DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY` (`minSegmentMs: 1500`) explicitly |
| `continuous_frames` | ✅ | Fixed windows; `checkpointIntervalMs` must be ≥ 1500 |
| `speech_vad_model` | ❌ | Speech-only windows miss sirens, music, and other non-speech events |
| `speech_pyannote_segmentation` | ❌ | Same reason — speech-only cuts |

### Live span floor (`AUDIO_TAGGING_LIVE_MIN_SPAN_MS`)

Live workers skip spans shorter than **1500 ms**. The JS layer rejects policies that cannot meet that floor:

| Evaluator | Constraint |
| --- | --- |
| `speech_energy_silence` | `minSegmentMs` and `maxSegmentMs` ≥ 1500 (and `max ≥ min`) |
| `continuous_frames` | `checkpointIntervalMs` ≥ 1500 |

```ts
const pipeline = await tagger.tag(audioIn, textOut, {
  segmentation: {
    mode: 'auto',
    policy: DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY,
  },
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Offline path: [audio-tagging-offline.md](audio-tagging-offline.md#segmentation-optional).

## Models

Same packs as [audio-tagging-offline.md#models](audio-tagging-offline.md#models).

## Pipeline handle

Same control surface as other streaming / live-overload features ([streaming-pipelines-overview.md](streaming-pipelines-overview.md)):

| Method | Behavior |
| --- | --- |
| `stop()` | Stop tagging, flush remaining committed spans, resolve `completed` with `reason: 'stopped'`. |
| `flush()` | Tag **already-committed** spans. Open tail emits on `stop` / input finalize. |
| `reset()` | Clears progress counters while the pipeline remains running. |
| `getStatus()` | `{ pipelineId, isRunning, chunksProcessed, unitsRead, unitsWritten, error }` |
| `completed` | Resolves on graceful finalize (`completed`), `stop()` (`stopped`), or when an output buffer is finalized while the pipeline runs (`outputFinalized`). A second live start on the same engine stops the running pipeline (`reason: 'stopped'`) and then starts. Rejects on fatal errors with the module code of the failure (`PIPELINE_FAILED` only when native sends no code). |

## API reference

Factory, detection, and model init are the same as offline — see [audio-tagging-offline.md](audio-tagging-offline.md#api-reference).

### `tagger.tag(audioIn, textOut, options)`

Starts a live overload pipeline: tags each committed audio span with offline CED/Zipformer weights, commits the primary event name to `textOut`, and returns a pipeline handle.

```ts
tag(
  audioIn: LiveAudioBufferIdSource,
  textOut: LiveTextBufferIdSource,
  options: AudioTaggingLivePipelineOptions
): Promise<AudioTaggingPipelineHandle>;
```

**Constraints:** both buffers must be live; `segmentation.policy` required (`speech_energy_silence` or `continuous_frames`); span floor ≥ `AUDIO_TAGGING_LIVE_MIN_SPAN_MS` (1500).

```ts
const pipeline = await tagger.tag(audioIn, textOut, {
  topK: 5,
  segmentation: {
    mode: 'auto',
    policy: DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY,
  },
  onSegment: (e) => console.log(e.segmentIndex, e.result.primary?.name),
});
```

## Optional `targetSegmentBuffer`

Pass a **live** segment buffer (`seg_live_*`) to append the same payload as offline (`payload.source: 'audioTagging'`). Offline `targetSegmentBuffer` ids are rejected (`AUDIO_TAGGING_INVALID_ARGUMENT`).

## Speech payload (`source: 'audioTagging'`)

Same contract as offline — each tagged span appended to `targetSegmentBuffer` is `kind: 'speech'` with `{ source: 'audioTagging', primaryName?, events? }`. Full shape: [audio-tagging-offline.md#speech-payload-source-audiotagging](audio-tagging-offline.md#speech-payload-source-audiotagging).

### LiveText encoding

Each committed span also writes one LiveText segment to `textOut`:

| Field | Value |
| --- | --- |
| `text` | Primary event `name` (highest probability) |
| `source` | `'audio_tagging'` |
| `timestampsUs` | `[startUs, endUs]` (µs) |
| `meta.durationUs` | Span duration in µs |
| `meta.events` | Nested top-K array `[{ name, index, prob }]` |

LiveText `meta` is a Fabric-safe JSON tree. The JS `onSegment` callback maps it into `AudioTaggingLiveSegmentEvent.result`.

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Mic / file ingest | `LiveAudioBuffer` (`live_*`) | Mandatory Auto segmentation on the live path. |
| Offline pack | Same CED / Zipformer engine | Factory/detect: [audio-tagging-offline.md](audio-tagging-offline.md). |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Live text HUD | `LiveTextBuffer` (`txt_live_*`) | Primary event name per committed span. |
| Optional segment timeline | `LiveSegmentBuffer` (`seg_live_*`) | `targetSegmentBuffer` with `payload.source: 'audioTagging'`. |

```mermaid
flowchart LR
  A[LiveAudioBuffer] --> B["tag live overload"]
  B --> C[LiveTextBuffer]
  B --> D[Optional LiveSegmentBuffer]
```

Shared lifecycle: [streaming-pipelines-overview.md](streaming-pipelines-overview.md).

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onSegment` | `AudioTaggingLiveSegmentEvent` | after each committed span is tagged | feature callback — already includes `result` / ranges (no buffer pull) |

`tag(..., { onSegment })` is the usual product path. Raw `LiveTextBuffer` observation on `textOut` is **notify + pull** (`readLiveTextSegment`). Canonical detail: [textbuffer-streaming — Committed text segments](textbuffer-streaming.md#committed-text-segments-onsegment-no-polling).

Shapes: [Types](#types) · offline result fields: [audio-tagging-offline.md](audio-tagging-offline.md#types).

```ts
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
} from 'react-native-sherpa-onnx/textbuffer';

const textOut = await createEmptyLiveTextBuffer({
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`textOut #${e.segmentIndex}`, `total=${e.totalSegments}`);

    // only when you need richness (primary name / meta on the buffer):
    const seg = await readLiveTextSegment(e, { includeMeta: true });
    console.log(seg?.text, seg?.meta);
  },
});

await tagger.tag(audioIn, textOut, {
  segmentation: { mode: 'auto', policy: DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY },
  // feature callback — already includes result (no pull):
  onSegment: (e) => console.log(e.segmentIndex, e.result.primary?.name),
});
```

## Types

### Live-only audio-tagging types (`react-native-sherpa-onnx/audio-tagging`)

| Type | Description |
| --- | --- |
| `AudioTaggingLivePipelineOptions` | Mandatory `segmentation.policy`; optional `topK`, `onSegment`, `targetSegmentBuffer` |
| `AudioTaggingLiveSegmentEvent` | Per-span live callback: ranges + `result: AudioTaggingResult` |
| `AudioTaggingPipelineHandle` | Extends `StreamingPipelineHandle` — live run control surface |
| `AUDIO_TAGGING_LIVE_MIN_SPAN_MS` | Runtime constant `1500` — live span floor |
| `StreamingPipelineCompletion` | `{ reason: 'completed' \| 'outputFinalized' \| 'stopped' }` from `completed` |
| `StreamingPipelineStatus` | Snapshot from `getStatus()` |

Engine, detect, and offline result types: [audio-tagging-offline.md](audio-tagging-offline.md#types).

## Error codes

- Import `AudioTaggingErrorCode` as a type from `react-native-sherpa-onnx/audio-tagging` for the corresponding code strings.

| Code / token | Typical reason |
| --- | --- |
| `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` | Missing `segmentation` / `policy`, or `mode !== 'auto'`. Also when `attachedSegmentationEngineId` or `segmentLiveBufferId` is missing. |
| `AUDIO_TAGGING_INVALID_ARGUMENT` | Non-live audio/text, bad span policy, non-live `targetSegmentBuffer`, or a blank `instanceId`. |
| `AUDIO_TAGGING_INSTANCE_NOT_FOUND` | No usable engine for the instance: destroyed, or its re-init failed (also when that happens while the pipeline starts). A live pipeline whose engine is destroyed or re-initialized ends quietly with completion reason `stopped`. A method of an engine object after its own `destroy()` throws `AUDIO_TAGGING_DESTROYED` in JS instead (no native call). |
| `AUDIO_TAGGING_BUFFER_NOT_FOUND` | A live audio, text or segment buffer id is unknown or released. |
| `AUDIO_TAGGING_BUFFER_KIND_MISMATCH` | A buffer is not the required kind. |
| `AUDIO_TAGGING_BUFFER_NOT_RECORDING` | The live audio input, live text output or target segment output is not recording. |
| `AUDIO_TAGGING_PIPELINE_ALREADY_RUNNING` | A running pipeline of this engine did not stop in time to be replaced (the new start does not run). |
| `SEGMENTATION_BUFFER_NOT_RECORDING` | With `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches. |
| `AUDIO_BUFFER_INVALIDATED` | The live audio buffer passed as input was moved into an offline buffer and is no longer valid when the pipeline starts; the start rejects and nothing runs (the buffer is reported as moved, not as not found). `completed` rejects with it too when the input is released while it still records (the pipeline ends instead of waiting). |
| `AUDIO_TAGGING_TAG_FAILED` | Live start / tag path failed. |
| `PIPELINE_FAILED` | Fallback `code` of `completed` for a fatal error when native sends no module code. |
| `AUDIO_TAGGING_*` / `SEGMENT_*` | Same codes as [offline audio tagging](audio-tagging-offline.md#error-codes). |

## Use case examples

<details>
<summary>Live tags via `onSegment` while mic audio is still flowing</summary>

Start tagging with a mandatory segmentation policy, open the mic, and update the UI from `onSegment` — tags appear before you finalize or await `completed`.

```ts
import {
  createAudioTagging,
  DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY,
} from 'react-native-sherpa-onnx/audio-tagging';
import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { createEmptyLiveTextBuffer, releasePipelineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';

const tagger = await createAudioTagging({
  modelSource: { kind: 'fs', path: '/path/to/audio-tagging' },
});
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const textOut = await createEmptyLiveTextBuffer({ maxSegments: 512 });

const pipeline = await tagger.tag(audioIn, textOut, {
  topK: 5,
  segmentation: { mode: 'auto', policy: DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY },
  // feature callback — already includes result (no pull):
  onSegment: (e) => console.log('tags', e.segmentIndex, e.result.primary?.name),
});
const mic = await startMicToLiveAudioBuffer(audioIn);

await new Promise((r) => setTimeout(r, 20_000));

await mic.stop();
await finalizeLiveAudioBuffer(audioIn);
await pipeline.completed;

await tagger.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>File ingest overlapping the tagging pipeline</summary>

Ingest a recording into the live ring while the pipeline commits tags; await `ingest.done` then finalize — no need to block the whole clip before the first tag.

```ts
import {
  createAudioTagging,
  DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY,
} from 'react-native-sherpa-onnx/audio-tagging';
import {
  createEmptyLiveAudioBuffer,
  ingestFileToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const tagger = await createAudioTagging({ modelSource: { kind: 'fs', path: '/path/to/audio-tagging' } });
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const textOut = await createEmptyLiveTextBuffer({
  maxSegments: 512,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`textOut #${e.segmentIndex}`);
    // only when you need richness:
    const seg = await readLiveTextSegment(e);
    console.log(seg?.text);
  },
});

const pipeline = await tagger.tag(audioIn, textOut, {
  segmentation: { mode: 'auto', policy: DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY },
});
const ingest = await ingestFileToLiveAudioBuffer(audioIn, { kind: 'fs', path: '/path/to/scene.wav' });

await ingest.done;
await finalizeLiveAudioBuffer(audioIn);
await pipeline.completed;

await tagger.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>Graceful teardown: finalize → await `completed`</summary>

After stopping capture, finalize the input so the last speech span can commit, then await the pipeline before releasing buffers.

```ts
await mic.stop();
await finalizeLiveAudioBuffer(audioIn);
await pipeline.flush();
await pipeline.completed;
await tagger.destroy();
```

</details>

## Example app


| ![Audio tagging: live overload mode with an initialized zipformer model](./images/example/audio_tagging_live_1.png) | ![Audio tagging: auto segmentation with the energy/silence evaluator settings](./images/example/audio_tagging_live_2.png) | ![Audio tagging: live segments each labeled Whistling with top-K bars](./images/example/audio_tagging_live_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Audio tagging screen in live overload mode — left: Live overload selected with the model picker and the initialized model; middle: the auto segmentation settings with the energy/silence evaluator and the live file input; right: the live segment list with the last primary label and the top-K scores of the first window.*


The monorepo example exposes **Audio tagging (live overload)** (`example/src/screens/audio-tagging/AudioTaggingScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#audio-tagging-live-overload).

---

## See also

- [Audio tagging (offline)](audio-tagging-offline.md)
- [Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)
- [Segmentation engine](segmentation-engine.md)
- [Pipeline audio buffers — streaming](audiobuffer-streaming.md)
- [Pipeline text buffers — live](textbuffer-streaming.md)
- [Spoken language identification (live overload)](language-identification-live.md) — same live-overload pattern

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer**. Full details: [native-diagnostics.md](./native-diagnostics.md).
