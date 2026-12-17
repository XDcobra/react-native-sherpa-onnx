# TTS (live overload)

> **Live overload** — not a streaming TTS model.
>
> Live text is sliced by mandatory text segmentation; each committed chunk is synthesized natively with the same offline TTS weights into a live audio buffer. There is no separate online/streaming TTS engine in sherpa-onnx.

## Introduction

On-device **live-pipeline** synthesis via live overload on the offline TTS engine. Useful when text arrives continuously (e.g. from a live STT buffer or network stream) and you want high-fidelity offline models (VITS, Kokoro, Pocket, Zipvoice, Matcha, Supertonic, …) without native online decoding.

Import path: **`react-native-sherpa-onnx/tts`**.

Factory / detect / models: [tts-offline.md](tts-offline.md#api-reference).

Shared handle lifecycle: [streaming-pipelines-overview.md](streaming-pipelines-overview.md).

## Quick start

```ts
import { createTts } from 'react-native-sherpa-onnx/tts';
import {
  createEmptyLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  finalizeLiveTextBuffer,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';

const tts = await createTts({
  modelSource: { kind: 'fs', path: '/absolute/path/to/vits-piper-en' },
  modelType: 'vits',
});

const sr = await tts.getSampleRate();
const textIn = await createEmptyLiveTextBuffer();
const audioOut = await createEmptyLiveAudioBuffer({
  sampleRate: sr,
  channelCount: 1,
});

const handle = await tts.synthesize(textIn, audioOut, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'text_synthetic_auto', maxLengthChars: 500 },
  },
  // sid?, speed?, lang?, numSteps?, silenceScale?, voiceClone?, onSegment? — see Types
});

// Append / stream text into textIn, then finalize when the session ends
await finalizeLiveTextBuffer(textIn);
const completion = await handle.completed;
console.log(`Synthesized ${completion.unitsWritten} samples`);

await finalizeLiveAudioBuffer(audioOut);
await releasePipelineTextBuffer(textIn);
await releasePipelineAudioBuffer(audioOut);
await tts.destroy();
```

`finalizeLiveTextBuffer(textIn)` drains remaining text spans and lets `completed` resolve. Prefer that over an early `stop()` when the session ends naturally.

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Text in** | [`LiveTextBuffer`](textbuffer-streaming.md) (`txt_live_*`) | Offline uses `OfflineTextBuffer` (`txt_off_*`) |
| **Audio out** | [`LiveAudioBuffer`](audiobuffer-streaming.md) (`live_*`) | Sample rate must match model; offline uses empty `OfflineAudioBuffer` (`off_*`) |
| **Return** | `TtsPipelineHandle` | Offline: `TtsSynthesisResult` / void path |
| **Engine** | Same `TtsEngine` as offline (`createTts`) | `synthesize(LiveText, LiveAudio, options)` |
| **Pipeline handle** | `TtsPipelineHandle` | `stop` / `flush` / `reset` / `getStatus` / `completed` |

Mixed live/offline arguments throw `TTS_INVALID_ARGUMENT`.

## Segmentation (Mandatory)

Live TTS must cut the incoming text stream into committed chunks before each offline synthesize step. `options.segmentation.policy` is **required** (`PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` if missing or `mode` is `'off'`). Commit-only — no partial audio between boundaries.

**Modes:** `'auto'` only (policy required). `'off'` / `'manual'` are not supported on the live path.

| Evaluator | Supported | Notes |
| --- | --- | --- |
| `text_synthetic_auto` | ✅ **Default** | Sentence / length commits on the live text buffer; typical `maxLengthChars: 500` |
| `text_punctuation_assisted` | ✅ | Needs `policy.punctuationInstanceId`; then same split as synthetic |
| Speech / frame evaluators | ❌ | Audio-domain policies are not used for TTS live overload |

Text-domain engines commit on the `LiveTextBuffer` itself — no separate `seg_live_*` input.

```ts
await tts.synthesize(textIn, audioOut, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'text_synthetic_auto', maxLengthChars: 500 },
  },
});
```

Full policy reference: [segmentation-engine.md](segmentation-engine.md). Offline Auto: [tts-offline.md](tts-offline.md#segmentation-optional).

## Models

Same packs as offline — see [tts-offline.md — Models](tts-offline.md#models).

## Pipeline handle

Same control surface as other streaming / live-overload features ([streaming-pipelines-overview.md](streaming-pipelines-overview.md)):

| Method | Behavior |
| --- | --- |
| `stop()` | Cancel: ends the span that is being synthesized and drops its audio, does not start the committed spans still queued, resolves `completed` with `reason: 'stopped'`. See [Stop inside a span](#stop-inside-a-span). |
| `flush()` | Synthesize **already-committed** text spans. Open tail emits on `stop` / input finalize. |
| `reset()` | No effect on a running synthesis: the pipeline keeps running and a span in progress is not cancelled. |
| `getStatus()` | `{ pipelineId, isRunning, chunksProcessed, unitsRead, unitsWritten, error }` |
| `completed` | Resolves on graceful finalize (`completed`), `stop()` (`stopped`), or when the live audio output is finalized while the pipeline runs (`outputFinalized`). A second live `synthesize` on the same engine rejects with `TTS_PIPELINE_ALREADY_RUNNING`. Rejects on fatal errors with the module code of the failure (`TTS_OUT_OF_MEMORY`, `TTS_GENERATE_FAILED`, `TTS_LEXICON_MISSING`, `TTS_INSTANCE_NOT_FOUND`, ...; `PIPELINE_FAILED` only when native sends no code). |

### Stop inside a span

A committed span can hold many sentences (for example with `maxLengthChars: 500`), and the model used to finish all of them before `stop()` took effect. Now the worker synthesizes with a generation callback that the model polls, and `stop()` (and handle release) makes it return 0:

- Most models (VITS/Piper, Kokoro, Matcha, Kitten, ...) end after the sentence they are on. A single very long sentence still runs to its end.
- Models that report finer progress end sooner: ZipVoice after the current flow-matching step (ZipVoice cloning is batch only, see [tts-offline.md](tts-offline.md)).
- Audio of the span that was ended is dropped, not appended to `audioOut`; audio of spans that finished before the stop stays. No empty chunks are written.
- Committed spans still queued when `stop()` arrives are not synthesized. To synthesize them, `flush()` or finalize the text buffer first and `await completed`.
- `flush()` never cancels: it finishes the span in progress and then synthesizes the committed spans. `reset()` does not cancel either.

Android and iOS behave the same.

## API reference

Factory, detection, and model init are the same as offline — see [tts-offline.md](tts-offline.md#api-reference).

### `tts.synthesize(LiveText, LiveAudio, options)`

Starts a live overload pipeline: reads committed text segments from `textIn`, synthesizes each with offline weights, writes PCM into `audioOut`.

```ts
synthesize(
  textIn: LiveTextBufferIdSource,
  audioOut: LiveAudioBufferIdSource,
  options: TtsLivePipelineOptions
): Promise<TtsPipelineHandle>;
```

**Constraints:** both buffers must be live; `audioOut.sampleRate` must equal `await tts.getSampleRate()`; `segmentation.policy` required with a text-domain evaluator.

```ts
const handle = await tts.synthesize(textIn, audioOut, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'text_synthetic_auto', maxLengthChars: 500 },
  },
  sid: 0,
  speed: 1.0,
});
```

## Pipeline composition

```mermaid
flowchart LR
  A[LiveTextBuffer] --> B["createTts().synthesize live overload"]
  B --> C[LiveAudioBuffer]
  C --> D[PCM Player or downstream]
```

More patterns: [feature-pipelines.md](feature-pipelines.md) · shared lifecycle: [streaming-pipelines-overview.md](streaming-pipelines-overview.md).

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onSegment` | `SpeechSegment` (`react-native-sherpa-onnx/segment`) | after each committed text span is synthesized | feature callback — already includes span indexes / ranges (no buffer pull) |

`synthesize(..., { onSegment })` is the usual product path (maps live-audio notify → `SpeechSegment` via `liveAudioNotifyToSpeechSegment`). Live **audio** output progress uses `audioOut` buffer events (`onFramesAppended` — scalar metadata, no PCM dump). Raw audio `onSegment` is **notify + pull**. If you also observe `textIn` commits, that path is **notify + pull** (`readLiveTextSegment`). Canonical detail: [textbuffer-streaming — Committed text segments](textbuffer-streaming.md#committed-text-segments-onsegment-no-polling) · [audiobuffer-streaming](audiobuffer-streaming.md#live-buffer-callbacks-onframesappended-vs-onsegment).

Shapes: [Types](#types) · offline progress fields: [tts-offline.md](tts-offline.md#types).

```ts
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
} from 'react-native-sherpa-onnx/textbuffer';

const textIn = await createEmptyLiveTextBuffer({
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`textIn #${e.segmentIndex}`, `total=${e.totalSegments}`);

    // only when you need richness (committed text body):
    const seg = await readLiveTextSegment(e);
    console.log(seg?.text);
  },
});

const handle = await tts.synthesize(textIn, audioOut, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'text_synthetic_auto', maxLengthChars: 500 },
  },
  // feature callback — already includes segmentIndex (no pull):
  onSegment: (e) => console.log(e.segmentIndex),
});
```

## Types

### Live-only TTS types (`react-native-sherpa-onnx/tts`)

| Type | Description |
| --- | --- |
| `TtsLivePipelineOptions` | Extends `LiveOfflinePipelineBaseOptions` with mandatory `segmentation.policy`; plus `sid?`, `speed?`, `lang?`, `numSteps?`, `silenceScale?`, `voiceClone?`, `phonemeCodepoints?` / `tokens?` (same exclusive pair as batch), `onSegment?`. Live `numSteps`: **Supertonic** without clone, or **Pocket** with `voiceClone`. Live Zipvoice cloning is not supported (batch only — see [tts-offline.md](tts-offline.md)). |
| `TtsPipelineHandle` | Extends `StreamingPipelineHandle` — control surface for the live run |

Model types, offline `synthesize` options, and detect results: [tts-offline.md](tts-offline.md#types).

## Engine registry

Batch, streaming and live synthesis of one instance share one native engine registry. A live pipeline holds the engine for its whole run; creating the engine again stops the pipeline, waits for the running segment, releases the old engine and then loads the new one, and destroying it stops the pipeline and frees the engine when its running segment ends (see [tts-offline.md](tts-offline.md#createttsoptions) and the shared [engine lifecycle](engine-lifecycle.md)). `updateParams` never stops a pipeline: while one runs on the instance it rejects with `TTS_INSTANCE_BUSY`. A pipeline whose engine is destroyed or re-created under it ends as `stopped`, without an error. A start checks in one order on both platforms: the instance, the buffers, a pipeline already running on the instance (`TTS_PIPELINE_ALREADY_RUNNING`), the reference audio (`TTS_PIPELINE_VOICE_CLONE_REF_NOT_FOUND`), then the options against the model type (`TTS_NUM_STEPS_*`, `TTS_PIPELINE_VOICE_CLONE_UNSUPPORTED`, `TTS_INVALID_ARGUMENT`). The reference audio is held for the whole run: releasing its buffer afterwards does not change the voice of the running pipeline. The generation options (`sid`, `speed`, `silenceScale`, `lang`, `numSteps`, `voiceClone`) are parsed by the same native code as `synthesize` of the offline engine, so `silenceScale` and `lang` act the same on every path.

## Error codes

- Import `TtsErrorCode` as a type from `react-native-sherpa-onnx/tts` for the corresponding code strings.

| Error code | Typical reason |
| --- | --- |
| `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` | Missing / invalid `segmentation.policy`, or `mode` is `'off'`. |
| `TTS_INVALID_ARGUMENT` | Live/offline overload mismatch (mixed buffer kinds). |
| `TTS_DESTROYED` | A method was called after `destroy()`. |
| `TTS_INSTANCE_NOT_FOUND` | No usable engine for the instance: unknown, destroyed, or its re-create failed. A re-create or a destroy of the instance stops its running pipeline (it completes with reason `stopped`). A method of an engine object after its own `destroy()` throws `TTS_DESTROYED` in JS instead (no native call). |
| `TTS_BUFFER_NOT_FOUND` | Input live text, output live audio or segment buffer id is missing, unknown or released. |
| `TTS_BUFFER_KIND_MISMATCH` | A buffer is not the required kind. |
| `AUDIO_BUFFER_INVALIDATED` | The output live audio buffer was moved into an offline buffer before the pipeline started; the start rejects and nothing runs. |
| `TTS_BUFFER_NOT_RECORDING` | The input text buffer or the output audio buffer is not recording. |
| `TTS_SAMPLE_RATE_MISMATCH` | Output buffer sample rate does not match the model. |
| `TTS_PIPELINE_ALREADY_RUNNING` | A pipeline is already running for this engine; a second start is rejected. |
| `SEGMENTATION_BUFFER_NOT_RECORDING` | With `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches. |
| `TTS_PIPELINE_VOICE_CLONE_UNSUPPORTED` | Voice cloning in pipeline mode is only supported for Pocket TTS. |
| `TTS_PIPELINE_VOICE_CLONE_REF_NOT_FOUND` | Reference audio buffer is unknown or empty. |
| `TTS_LEXICON_MISSING` | The model has no text frontend (`acceptsText` is `false`) and the options carry no `tokens` / `phonemeCodepoints`: `synthesize` rejects at start. If it still reaches the worker, it is a fatal completion code: the pipeline stops at the first segment. |
| `TTS_OFFLINE_LIVE_PIPELINE_FAILED` | The offline-model live pipeline could not be started. |
| `TTS_NUM_STEPS_UNSUPPORTED` / `TTS_NUM_STEPS_REQUIRES_VOICE_CLONE` | `numSteps` on a model that ignores it, or on Zipvoice / Pocket without `voiceClone` (checked at start). |
| `TTS_INTERNAL_ERROR` | The segmentation engine gave no segment buffer for a speech-domain policy (a bug: report it). |
| `PIPELINE_FAILED` | Fallback `code` of `completed` for a fatal error when native sends no module code. |
| Other `TTS_*` / `TTS_OUT_OF_MEMORY` | Same codes as [offline TTS](tts-offline.md#error-codes) where applicable. |

## Use case examples

<details>
<summary>Append text while PCM playback already drains synthesized audio</summary>

Start live TTS and a player on the output ring first, then keep appending text segments — audio starts playing before you finalize the text buffer or await `completed`.

```ts
import { createTts } from 'react-native-sherpa-onnx/tts';
import {
  createEmptyLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  appendLiveTextSegment,
  finalizeLiveTextBuffer,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm';

const tts = await createTts({
  modelSource: { kind: 'fs', path: '/path/to/tts-model' },
  modelType: 'auto',
});
const sr = await tts.getSampleRate();
const textIn = await createEmptyLiveTextBuffer({ maxSegments: 256 });
const audioOut = await createEmptyLiveAudioBuffer({ sampleRate: sr, channelCount: 1 });

const pipeline = await tts.synthesize(textIn, audioOut, {
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'text_synthetic_auto', maxLengthChars: 200 },
  },
});
const player = await createPcmPlayer(audioOut);

await appendLiveTextSegment(textIn, 'Hello from live TTS.');
await appendLiveTextSegment(textIn, 'More sentences keep synthesizing while playback continues.');
// player is already draining frames — do not await pipeline.completed yet

await finalizeLiveTextBuffer(textIn);
await pipeline.completed;
await finalizeLiveAudioBuffer(audioOut);
await player.stop();
await tts.destroy();
await releasePipelineTextBuffer(textIn);
await releasePipelineAudioBuffer(audioOut);
```

</details>

<details>
<summary>Flush mid-session, then finalize and await completion</summary>

Force a mid-run flush so pending phoneme/audio tails land in the output buffer, then finalize input and await the pipeline for teardown sequencing.

```ts
await appendLiveTextSegment(textIn, 'One more line before we wind down.');
await pipeline.flush();
await finalizeLiveTextBuffer(textIn);
const done = await pipeline.completed;
console.log('units written', done.unitsWritten);
await finalizeLiveAudioBuffer(audioOut);
```

</details>

<details>
<summary>Sentence-sized commits with `text_synthetic_auto`</summary>

Use auto text segmentation so each committed sentence synthesizes as it arrives — useful for chat-style token streams that never form one giant offline string.

```ts
const pipeline = await tts.synthesize(textIn, audioOut, {
  sid: 0,
  speed: 1.0,
  segmentation: {
    mode: 'auto',
    policy: { evaluator: 'text_synthetic_auto', maxLengthChars: 120 },
  },
  onSegment: (e) => console.log('synth commit', e.segmentIndex),
});

for (const line of chatLines) {
  await appendLiveTextSegment(textIn, line);
}
await finalizeLiveTextBuffer(textIn);
await pipeline.completed;
```

</details>

## Example app


| ![Streaming TTS: live overload engine, model choices and text segmentation](./images/example/tts_streaming_1.png) | ![Streaming TTS: text input, Start streaming and stream result with Play](./images/example/tts_streaming_2.png) | ![Streaming TTS: Streaming engine info note and text input](./images/example/tts_streaming_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Text-to-Speech (streaming) screen — left: the Live Overload engine with the model choices and the auto text segmentation settings; middle: the text input, the Start streaming button and the finalized stream result with Play; right: the Streaming engine selected, with the note that there are no real streaming TTS models, above the text input.*


The monorepo example exposes **Text-to-Speech (streaming)** (`example/src/screens/tts-streaming/StreamingTTSScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#text-to-speech-streaming).

---

## See also

- [Text-to-Speech (offline)](tts-offline.md)
- [Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)
- [Segmentation engine](segmentation-engine.md)
- [Pipeline text buffers — live](textbuffer-streaming.md)
- [Pipeline audio buffers — live / streaming](audiobuffer-streaming.md)
- [PCM Player](pcm-player.md)
- [Memory and models](memory-and-models.md)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
