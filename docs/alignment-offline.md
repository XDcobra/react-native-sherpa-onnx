# AlignmentEngine (buffer-first)

## Introduction

Offline forced alignment with a **buffer-first** API. Takes a reference transcript and waveform, writes time-aligned segments (`kind: 'alignment'`) into an offline segment buffer. Supports proportional, estimated, accurate (wav2vec2 CTC), and VAD-anchored modes. An engine owns its alignment model: `createAlignment({ model })` loads it, `destroy()` frees it.

Import path: **`react-native-sherpa-onnx/alignment`**.

## Modes

| Mode | Needs | Segment payload `timingMode` |
| --- | --- | --- |
| `proportional` | text + audio duration | `proportional` |
| `estimated` | text + `segmentSampleCounts` | `estimated` |
| `accurate` | text + audio + the engine's wav2vec2 model (`createAlignment({ model })`; row 3 one-shot, or rows 4a/4b with segmentation auto) | `accurate` |
| `vad` | text + VAD `speech` anchors from `seg_off_*` | `vad` |

Granularity rules:
- `proportional` / `estimated`: `sentence` or `word`
- `accurate` (row 3): `sentence`, `word`, or `character`
- `accurate` + segmentation auto (rows 4a/4b): `sentence` or `word`
- `vad`: `sentence` or `word` (`character` rejected)

### Detailed behavior matrix (mode x granularity)

At the native boundary, an empty or whitespace-only granularity defaults to
`sentence`. Use an explicit granularity supported by the selected mode in TypeScript.

| Mode | Granularity | Input assumptions | Runtime behavior | Notes |
| --- | --- | --- | --- | --- |
| `proportional` | `sentence`, `word` | Offline text + offline audio duration | Splits text by granularity and distributes timing by text weight over full audio duration | No acoustic boundaries; purely duration/text-weight based |
| `estimated` | `sentence`, `word` | Offline text + `segmentSampleCounts` (+ optional `sampleRate`) | Uses estimated chunk/sample timeline to assign timestamps | Not forced alignment; quality depends on provided chunk counts |
| `accurate` | `sentence`, `word`, `character` | Offline text + offline audio + the engine's wav2vec2 alignment model | CTC forced alignment on waveform and text | `character` is supported only in plain `accurate` (without segmentation) |
| `vad` | `sentence`, `word` | Offline text + VAD speech anchors from `seg_off_*` | Splits text by granularity, then maps units monotonically to VAD speech anchors (`vadMonotonicWeightDP`) and writes `alignment` segments only for mapped units | If `textUnits > vadAnchors`, multiple units merge into one output segment |
| `accurate` + `mappingStrategy: 'asr_mediated'` | `sentence`, `word` | Offline text + offline audio + wav2vec2 + speech anchors + hypothesis text buffer with token timestamps | Linker-assisted per-anchor accurate alignment (asrMediated, row 4a) | Missing timestamps reject with `ALIGNMENT_ASR_HYPOTHESIS_MISSING_TIMESTAMPS`; no fallback |
| `accurate` + `mappingStrategy: 'chunked_forced_ctc'` | `sentence`, `word` | Offline text + offline audio + wav2vec2 + speech anchors | Cursor-driven per-anchor forced CTC (chunkedForcedCtc, row 4b) | Emits deterministic progress/residual warnings; no fallback |

Chunked forced CTC omits link `confidence`. The native diagnostic `ctcBlankRatio` measures
the fraction of blank frames. Even a correct alignment can have many blank frames.

For `vad` mode, mismatch behavior is deterministic by design:
- `textUnits > vadAnchors`: multiple text units can be merged into one anchor/segment.
- `vadAnchors > textUnits`: extra anchors remain unmapped (reported in diagnostics).
- No speech anchors: valid success path with `segmentsWritten = 0` (no reject).

For `accurate` with segmentation auto:
- `asrMediated` requires caller-provided hypothesis token timestamps.
- `chunkedForcedCtc` runs without ASR dependency.
- Both paths are anchor-constrained and deterministic; no silent fallback to other modes.

### Common surprises

- `vad + word` does **not** guarantee one output segment per word.
  - Output count follows available VAD speech anchors first, then text-unit mapping.
- Short utterances such as `"Hello World"` often become a single VAD speech anchor.
  - With one anchor and two words, output is typically one `alignment` segment with combined text.
- If you need long-form accurate alignment, prefer `accurate` with `segmentation.mode='auto'`:
  - `mappingStrategy: 'asr_mediated'` (`asrMediated`, row 4a)
  - `mappingStrategy: 'chunked_forced_ctc'` (`chunkedForcedCtc`, row 4b)

## Quick start

All modes share the same offline buffer setup:

```ts
import { createAlignment } from 'react-native-sherpa-onnx/alignment';
import { createStt } from 'react-native-sherpa-onnx/stt';
import { segmentOfflineBuffer } from 'react-native-sherpa-onnx/segment';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyOfflineSegmentBuffer,
  getOfflineSegmentBufferSegments,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';
import {
  createEmptyOfflineTextBuffer,
  createOfflineTextBufferFromText,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';

// 0) App-level model configuration: alignment + STT use FileSource;
//    speech_vad_model segmentation policy uses FileSource (detectVadModel).
const ALIGNMENT_MODEL: FileSource = {
  kind: 'fs',
  path: '/abs/path/to/wav2vec2-alignment-model',
};
const STT_MODEL: FileSource = {
  kind: 'fs',
  path: '/abs/path/to/stt-model',
};
const VAD_MODEL: FileSource = {
  kind: 'fs',
  path: '/abs/path/to/vad-model-dir-or-onnx',
};

// The engine loads its alignment model once, here, and keeps it until `destroy()`.
// Without `model` it serves proportional, estimated and vad only.
const engine = await createAlignment({ model: { modelSource: ALIGNMENT_MODEL } });
const textBuf = await createOfflineTextBufferFromText('Hello world.');
const audioBuf = await createOfflineAudioBufferFromFile({
  kind: 'fs',
  path: '/path/to/audio.wav',
});
const segmentOut = await createEmptyOfflineSegmentBuffer({
  sourceAudioBufferId: audioBuf,
});
```

### `proportional`

```ts
// No model, no chunks, no segmentation: pure duration/text-weight timing.
const write = await engine.alignTextToAudio(textBuf, audioBuf, segmentOut, {
  mode: 'proportional',
  granularity: 'sentence',
});
```

### `estimated`

```ts
// Uses caller-provided timeline chunks.
const write = await engine.alignTextToAudio(textBuf, audioBuf, segmentOut, {
  mode: 'estimated',
  granularity: 'word',
  chunks: {
    sampleRate: 16000,
    segmentSampleCounts: [3200, 4000, 2800],
  },
});
```

In estimated mode, sample counts are truncated to whole samples and clamped to the range from 0 to 2,147,483,647. Non-numeric and non-finite entries count as zero.

### `accurate` (plain)

```ts
// wav2vec2 CTC forced alignment over full offline audio with the engine's model.
const write = await engine.alignTextToAudio(textBuf, audioBuf, segmentOut, {
  mode: 'accurate',
  granularity: 'word',
});
```

The model, its execution provider and its thread count belong to the engine:

```ts
const engine = await createAlignment({
  model: {
    modelSource: { kind: 'fs', path: '/abs/path/to/wav2vec2-alignment-model' },
    provider: ['coreml', 'cpu'],
    numThreads: 2,
  },
});
```

## Mode examples

### `vad` (standalone)

```ts
// Uses VAD speech anchors from an existing offline segment buffer.
const write = await engine.alignTextToAudio(textBuf, audioBuf, segmentOut, {
  mode: 'vad',
  granularity: 'word',
  segmentation: {
    source: 'vad',
    segmentBuffer: vadSegmentBufferId, // seg_off_*
  },
});
```

### `accurate + auto` asrMediated (`asr_mediated`)

```ts
const stt = await createStt({
  modelSource: STT_MODEL,
  modelType: 'auto',
});

// 1) R = reference transcript (ground-truth script), not ASR output.
const textBuf = await createOfflineTextBufferFromText(
  'The full reference transcript that should be aligned to audio.'
);

// 2) input audio buffer for both STT and alignment.
const audioBuf = await createOfflineAudioBufferFromFile({
  kind: 'fs',
  path: '/path/to/audio.wav',
});

// 3) caller-owned output buffer where alignment segments will be written.
const segmentOut = await createEmptyOfflineSegmentBuffer({
  sourceAudioBufferId: audioBuf,
});

// 4) speech anchors (seg_off_*) from SegmentationEngine.
//    asr_mediated consumes these anchors via segmentation.anchorSegmentBuffer.
const anchorRef = await segmentOfflineBuffer(audioBuf, {
  evaluator: 'speech_vad_model',
  modelSource: VAD_MODEL,
  vadMinSpeechMs: 200,
  vadMinSilenceMs: 500,
});

// 5) H = ASR hypothesis buffer filled by STT.
//    Important: for asr_mediated, H must provide token timestamps.
const asrHypothesisOut = await createEmptyOfflineTextBuffer();
await stt.transcribe(audioBuf, asrHypothesisOut, {
  segmentation: { mode: 'off' },
});

// 6) accurate + auto + asr_mediated:
//    - textIn: reference text R
//    - audioIn: full offline audio
//    - anchorSegmentBuffer: speech anchors from step 4
//    - hypothesisTextBuffer: STT hypothesis H from step 5
const write = await engine.alignTextToAudio(textBuf, audioBuf, segmentOut, {
  mode: 'accurate',
  granularity: 'word',
  segmentation: {
    mode: 'auto',
    anchorSegmentBuffer: anchorRef,
    mappingStrategy: 'asr_mediated',
    asr: {
      hypothesisTextBuffer: asrHypothesisOut,
    },
  },
});

// Optional: link map handle for cross-domain text<->speech relations.
console.log(write.outputSegmentBufferId, write.segmentsWritten, write.linkMap);

// 7) cleanup (important for long-running apps).
await engine.destroy().catch(() => {});
await stt.destroy().catch(() => {});
await releasePipelineTextBuffer(textBuf).catch(() => {});
await releasePipelineTextBuffer(asrHypothesisOut).catch(() => {});
await releasePipelineSegmentBuffer(anchorRef.segmentBufferId).catch(() => {});
await releasePipelineSegmentBuffer(segmentOut).catch(() => {});
await releasePipelineAudioBuffer(audioBuf).catch(() => {});
```

### `accurate + auto` chunkedForcedCtc (`chunked_forced_ctc`)

```ts
const write = await engine.alignTextToAudio(textBuf, audioBuf, segmentOut, {
  mode: 'accurate',
  granularity: 'word',
  segmentation: {
    mode: 'auto',
    anchorSegmentBuffer: vadSegmentOut,
    mappingStrategy: 'chunked_forced_ctc',
  },
});
```

### Read result segments + cleanup (all modes)

```ts
const segments = await getOfflineSegmentBufferSegments(segmentOut, 0, 256);
const alignmentSegments = segments.filter((s) => s.kind === 'alignment');
console.log(write.outputSegmentBufferId, write.segmentsWritten, write.warningCode);

await releasePipelineTextBuffer(textBuf).catch(() => {});
await releasePipelineAudioBuffer(audioBuf).catch(() => {});
await releasePipelineSegmentBuffer(segmentOut).catch(() => {});
await engine.destroy().catch(() => {});
```

### Derive subtitle rows from alignment segments (app-layer)

Derive subtitle rows from `alignment` segments:

```ts
const subtitleRows = alignmentSegments.map((segment) => ({
  text: segment.payload?.text ?? '',
  startUs: Math.round((segment.startSample * 1e6) / Math.max(1, segment.sampleRate)),
  endUs: Math.round((segment.endSample * 1e6) / Math.max(1, segment.sampleRate)),
}));
```

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Text in** | [`OfflineTextBuffer`](textbuffer-offline.md) | Reference transcript |
| **Audio in** | [`OfflineAudioBuffer`](audiobuffer-offline.md) | Waveform to align against |
| **Segments out** | [`OfflineSegmentBuffer`](segmentbuffer-offline.md) | Caller-provided empty buffer; segments written with `kind: 'alignment'` |
| **Engine** | `AlignmentEngine` via `createAlignment` | `alignTextToAudio(textIn, audioIn, segmentOut, options)` |

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `wav2vec2` | `*.onnx` (alignment CTC model) | `model` |

Validate category: **`alignment`**. Needed for `mode: 'accurate'` only. Detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Alignment`).

## API reference

### `detectAlignmentModel(source, options?)`

Alignment-specific layout detection **without** initializing the engine. For category-unknown library scans, use [`detectModel`](model-detect.md) instead.

```ts
function detectAlignmentModel(
  source: FileSource,
  options?: { modelType?: AlignmentModelType; quantization?: QuantizationPreference }
): Promise<AlignmentDetectModelResult>;
```

```ts
const det = await detectAlignmentModel(
  { kind: 'fs', path: '/path/to/wav2vec2-alignment-model' },
  { modelType: 'auto' }
);
if (!det.success) throw new Error(det.error ?? 'Alignment detection failed');
```

### `createAlignment(options?)`

Creates an `AlignmentEngine`. With `options.model` the engine loads the alignment model once, here (the ONNX Runtime session is built under `model.provider`), and keeps it until `destroy()`. Without it the engine serves `proportional`, `estimated` and `vad` (`vad` mode runs on the segment buffers alone and uses no engine, so it does not hold the engine against a concurrent `destroy()`); an `accurate` call then throws `ALIGNMENT_MODEL_MISSING`.

```ts
function createAlignment(options?: AlignmentEngineOptions): Promise<AlignmentEngine>;

interface AlignmentEngineOptions {
  model?: AlignmentAccurateModelAuto | AlignmentAccurateModelCustom;
}

interface AlignmentEngine {
  readonly instanceId: string;
  readonly executionProvider?: ExecutionProvider; // set with a model
  readonly providerAttempts: readonly ProviderAttempt[]; // empty without a model
  alignTextToAudio: AlignTextToAudioFn;
  destroy(): Promise<void>;
}
```

```ts
const engine = await createAlignment({
  model: {
    modelSource: { kind: 'fs', path: '/abs/path/to/wav2vec2-alignment-model' },
    provider: ['coreml', 'cpu'],
    numThreads: 2,
  },
});
console.log(engine.executionProvider); // 'coreml', or 'cpu' when it fell back
```

The model options (the same on Android and iOS: one native resolve checks them before any model file is read):

| Option | Description |
| --- | --- |
| `numThreads` | whole number, default 0 (ONNX Runtime picks its own thread count; unlike the other engines the default is not 1). `0` and negative values mean the default too; a value that is not whole or not finite is rejected |
| `provider` | `ProviderRequest`, default `'cpu'`: a string is one attempt, a list is tried in order, nothing is added |
| `quantization` | auto model only (`modelSource`): the quantization preference of the model detection, honoured on both platforms |

`model.provider` is a `ProviderRequest` (see [Execution providers](./execution-providers.md)). `engine.executionProvider` names the attempt that created the model and `engine.providerAttempts` lists every attempt. Every engine owns its own model: two engines hold two models, there is no process-wide model cache, and `destroy()` of one frees only its own. `createAlignment` makes one native init call: the model detection (auto) or the path validation (custom) runs inside it, not in a call before it.

An option value that is not usable rejects with `ALIGNMENT_INVALID_ARGUMENT` naming the option, before any model file is read: `numThreads: 1.5` (never rounded), a non-finite number, or a value of the wrong type; so does a custom model with a required path missing. A model that cannot be found, detected or created rejects with `ALIGNMENT_INIT_FAILED`, `ALIGNMENT_PROVIDER_FAILED` (every attempt failed and the last one was not `cpu`; `error.userInfo` is `{ provider, phase: 'init', attempts }`) or `ALIGNMENT_OUT_OF_MEMORY` (`error.userInfo.attempts`). A vocabulary the engine was given (the `vocab.json` that model detection found in the model folder, or `customConfig.vocab`) that cannot be read or is not a usable vocabulary rejects `ALIGNMENT_INIT_FAILED` too, with an empty `attempts`: the engine never falls back to the English defaults for it, which would give wrong timings without a notice. Without a vocabulary the engine uses the English defaults; in custom mode a `vocab.json` next to the model is still used when it parses and ignored when it does not. A named vocabulary file that is empty is rejected like an unusable one. Memory: the model and its working memory stay allocated until `destroy()`; see [Memory and models](./memory-and-models.md).

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `ALIGNMENT_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `ALIGNMENT_INSTANCE_BUSY`. (`createAlignment` always makes a new id, so this is the native module level only.) Alignment has no live pipeline and no cancel hook: a running native call is not cancelled, it finishes on its engine. On iOS a JS reload (module invalidation) removes every alignment engine of the process with a bounded wait for the runs that still use one: the reloaded JS context cannot reach the old ids, and engines left behind would keep their models in memory (see [Memory and models](./memory-and-models.md)).

### `engine.alignTextToAudio(textIn, audioIn, segmentOut, options)`

Writes alignment segments into `segmentOut` (`seg_off_*`). Mode and granularity are on the options object; the model is the engine's. `segmentOut` must be a pre-created **empty** offline segment buffer.

```ts
alignTextToAudio(
  textIn: OfflineTextBufferIdSource,
  audioIn: OfflineAudioBufferIdSource,
  segmentOut: OfflineSegmentBufferIdSource,
  options:
    | AlignTextToAudioOptionsProportional
    | AlignTextToAudioOptionsEstimated
    | AlignTextToAudioOptionsVad
    | AlignTextToAudioOptionsAccurate
): Promise<AlignTextToAudioWriteResult>;
```

Four TypeScript overloads (no catch-all). Hover lists only the error codes for that `mode`. Calls on one engine run one at a time, in call order; engines run in parallel.

```ts
const write = await engine.alignTextToAudio(textBuf, audioBuf, segmentOut, {
  mode: 'proportional',
  granularity: 'sentence',
});
console.log(write.segmentsWritten);
```

**Cancel.** Pass an `AbortSignal` as `signal` (all modes). It is checked before the call starts. For `accurate` with `segmentation.mode: 'auto'` it is also checked before each anchor and before each retry of an anchor; an anchor that is already running in native code finishes first. Currently a cancel takes effect between anchors. The other modes run one native pass, so currently only an abort before it starts has an effect. On abort the promise rejects with an error whose `name` is `'AbortError'` and `code` is `'ORCHESTRATION_CANCELLED'` (check with `isOrchestrationCancelledError`), the SDK releases its temporary buffers and the link map it created, and `segmentOut` stays empty. No `onProgress` call follows the rejection. Currently, if the signal aborts while the last anchor runs, the call still resolves.

```ts
const controller = new AbortController();
const run = engine.alignTextToAudio(textBuf, audioBuf, segmentOut, {
  mode: 'accurate',
  segmentation: {
    mode: 'auto',
    anchorSegmentBuffer: vadSegmentOut,
    mappingStrategy: 'chunked_forced_ctc',
  },
  signal: controller.signal,
});
// elsewhere: controller.abort();
```

### `engine.destroy()`

Releases the engine's model. The `alignTextToAudio` calls of this engine that are running finish first, a `segmentation.mode: 'auto'` run with all of its anchors included; then the native destroy resolves at once and is never `ALIGNMENT_INSTANCE_BUSY`: a native call that still runs keeps the engine until it ends, and the model is freed then (a deferred free). Calls made after `destroy()` throw `ALIGNMENT_DESTROYED`. Calling it again returns the same promise. On both platforms, `destroy()` rejects with `ALIGNMENT_OUT_OF_MEMORY` if it runs out of memory or `ALIGNMENT_DESTROY_FAILED` for other unexpected release failures. Calling it again retries the release. New calls stay rejected in the meantime. `destroy()` does not cut a run short: to end a `segmentation.mode: 'auto'` run sooner, abort the `options.signal` it was started with (the run stops between anchors), then call `destroy()`. Android and iOS behave the same.

```ts
destroy(): Promise<void>;
```

```ts
await engine.destroy();
```

### `assertAlignmentGranularityForMode(mode, granularity)`

Throws if the `granularity` is not supported for the given `mode` (e.g. `character` with `vad`).

```ts
function assertAlignmentGranularityForMode(
  mode: 'proportional' | 'estimated' | 'aligned' | 'vad' | 'off',
  granularity: AlignmentGranularity
): void;
```

## Alignment payload

`alignTextToAudio` writes each timed unit into `segmentOut` as `kind: 'alignment'` with this payload. Downstream subtitle / timeline export reads `payload.text` and the sample ranges on the segment meta.

```ts
{
  text: string;
  timingMode: 'proportional' | 'estimated' | 'accurate' | 'vad';
  granularity: 'sentence' | 'word' | 'character';
  confidence?: number;
  tokenMetadata?: Record<string, unknown>;
  wordMetadata?: Record<string, unknown>;
  languageHints?: string[];
}
```

`timingMode` / `granularity` mirror the align options used for that run. See [segmentbuffer-offline.md](segmentbuffer-offline.md).

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Transcript input | `OfflineTextBuffer` (`txt_off_*`) | Required text source for all alignment modes. |
| Audio input | `OfflineAudioBuffer` (`off_*`) | Required waveform source for all alignment modes. |
| VAD anchor path | `OfflineSegmentBuffer` (`seg_off_*`) | Needed for `mode: 'vad'` and anchor-based accurate auto modes. |
| ASR hypothesis timestamps | `OfflineTextBuffer` (`txt_off_*`) | Required for `accurate_auto_asr` mapping strategy. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Alignment output | `OfflineSegmentBuffer` (`seg_off_*`) | `segmentOut` must be a pre-created offline segment buffer. |
| Subtitle export | Segment rows from `alignment` payloads | Convert segment timings to SRT/VTT at app layer. |
| Timeline post-processing | `SegmentLinkMap` (optional) | Use link metadata for richer composition graphs. |

```mermaid
flowchart LR
  A[OfflineTextBuffer] --> C[engine.alignTextToAudio]
  B[OfflineAudioBuffer] --> C
  C --> D[OfflineSegmentBuffer alignment segments]
  D --> E[Subtitle or timestamp export]
```

More end-to-end patterns: [feature-pipelines.md#alignment-offline-patterns](feature-pipelines.md#alignment-offline-patterns).

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `OrchestrationProgress` | start of each alignment step | coarse step-based; not sample-accurate |

Alignment supports optional coarse offline progress via `onProgress` on all `AlignTextToAudioOptions` variants.
The callback payload is `OrchestrationProgress` and follows offline orchestrator semantics:

- The event fires at the start of step `i` (before heavy work for that step).
- `fraction` follows `totalSegments > 0 ? currentSegment / totalSegments : 1`.
- This is not waveform-level progress and does not replace alignment warnings.
- In the multi-step paths (`chunked_forced_ctc`, `asr_mediated`) each event also carries `currentSegmentStartUs` and `currentSegmentEndUs`: the range of the current anchor in the input audio. Use them to place the progress on the audio timeline. The single-shot paths leave them out.

Quick per-mode summary:

| Mode path | `totalSegments` | Emission shape |
| --- | --- | --- |
| `accurate` + `segmentation.mode === 'auto'` + `chunked_forced_ctc` | `anchors.length` | multi-step (`currentSegment = anchor index`) |
| `accurate` + `segmentation.mode === 'auto'` + `asr_mediated` | `jobs.length` | multi-step (`currentSegment = job index`) |
| `accurate` without `auto` segmentation | `1` | single-shot (`currentSegment = 0`) |
| `proportional` | `1` | single-shot (`currentSegment = 0`) |
| `estimated` | `1` | single-shot (`currentSegment = 0`) |
| `vad` with speech anchors | `1` | single-shot (`currentSegment = 0`) |
| `vad` with zero speech anchors | n/a | no progress event (no alignment work) |

Example:

```ts
const write = await engine.alignTextToAudio(textBuf, audioBuf, segmentOut, {
  mode: 'accurate',
  granularity: 'word',
  segmentation: {
    mode: 'auto',
    anchorSegmentBuffer: anchorRef,
    mappingStrategy: 'chunked_forced_ctc',
  },
  onProgress: (p) => {
    console.log(
      `alignment progress ${p.currentSegment + 1}/${p.totalSegments} fraction=${p.fraction.toFixed(3)}`
    );
  },
});
```

Caveats:

- `onProgress` is coarse and step-based, not sample-accurate.
- In chunked paths, an invocation can terminate before reaching a conceptual final tick; callers should treat progress as a start-of-work signal, not completion proof.
- Use returned warnings / error codes for quality and failure diagnostics.

## Types

### Core alignment types (`react-native-sherpa-onnx/alignment`)

| Type | Description |
| --- | --- |
| `AlignmentModelType` | `AlignmentConcreteModelType \| 'auto'` |
| `AlignmentConcreteModelType` | `'wav2vec2'` |
| `AlignmentGranularity` | `'sentence' \| 'word' \| 'character'` |
| `AlignmentTimingMode` | `'proportional' \| 'estimated' \| 'aligned' \| 'accurate' \| 'vad'` |
| `AlignmentMappingStrategy` | `'asr_mediated' \| 'chunked_forced_ctc'` |
| `AlignTextToAudioOptions` | Union of `Proportional \| Estimated \| Accurate \| Vad` option types |
| `AlignTextToAudioOptionsProportional` | `{ mode: 'proportional'; granularity?: 'sentence' \| 'word'; language?: string }` |
| `AlignTextToAudioOptionsEstimated` | `{ mode: 'estimated'; chunks: AlignmentChunkTimeline; granularity?: 'sentence' \| 'word'; language?: string }` |
| `AlignTextToAudioOptionsAccurate` | `{ mode: 'accurate'; granularity?: 'sentence' \| 'word' \| 'character'; segmentation?: { mode: 'auto'; anchorSegmentBuffer; mappingStrategy; asr? } }` |
| `AlignmentEngineOptions` | `{ model?: AlignmentAccurateModelAuto \| AlignmentAccurateModelCustom }` |
| `AlignmentAccurateModelAuto` | `{ initMode?: 'auto'; modelSource: FileSource; quantization?; provider?; numThreads? }` |
| `AlignmentAccurateModelCustom` | `{ initMode: 'custom'; modelType: 'wav2vec2'; customConfig; provider?; numThreads? }` |
| `AlignTextToAudioOptionsVad` | `{ mode: 'vad'; granularity?: 'sentence' \| 'word'; segmentation: { source: 'vad'; segmentBuffer } }` |
| `AlignTextToAudioWriteResult` | `{ outputSegmentBufferId, segmentsWritten, linkMap?, warningCode?, warnings? }` |
| `AlignmentChunkTimeline` | `{ sampleRate: number; segmentSampleCounts: readonly number[] }` |
| `AlignmentAsrConfig` | `{ hypothesisTextBuffer: OfflineTextBufferIdSource }` |
| `AlignmentWarning` | `{ code: AlignmentWarningCode; message: string }` |
| `AlignmentWarningCode` | `'ALIGNMENT_PARTIAL_COVERAGE' \| 'ALIGNMENT_LOW_CONFIDENCE_UNIT_PRESENT' \| 'ALIGNMENT_ANCHOR_NO_PROGRESS' \| 'ALIGNMENT_UNALIGNABLE_TEXT_SKIPPED' \| 'ALIGNMENT_RESIDUAL_TOKENS_REMAINING'` |
| `AlignmentDetectModelResult` | Return of `detectAlignmentModel()` |
| `AlignmentEngine` | `instanceId`, `executionProvider?`, `providerAttempts`, `alignTextToAudio`, `destroy` |
| `AlignmentProgressCallbacks` | `{ onProgress?: (progress: OrchestrationProgress) => void }` |
| `AlignmentCancelOptions` | `{ signal?: AbortSignal }` (part of every `AlignTextToAudioOptions` variant) |
| `OrchestrationProgress` | Shared offline progress payload (`currentSegment`, `totalSegments`, `fraction`, …) |
| `OrchestrationErrorCode`, `isOrchestrationCancelledError` | Cancel error code (`ORCHESTRATION_CANCELLED`) and a guard for it |

### Related buffer types

| Type | Description |
| --- | --- |
| `OfflineTextBufferIdSource` | From `react-native-sherpa-onnx/textbuffer` |
| `OfflineAudioBufferIdSource` | From `react-native-sherpa-onnx/audiobuffer` |
| `OfflineSegmentBufferIdSource` | From `react-native-sherpa-onnx/segmentbuffer` |

See [audiobuffer-offline.md](audiobuffer-offline.md) · [textbuffer-offline.md](textbuffer-offline.md) · [segmentbuffer-offline.md](segmentbuffer-offline.md).

### Additional exported types

- `AlignmentCustomConfig`, `AlignmentCustomPathKey` — Explicit alignment model file layout and its file field names.
- `AlignmentResolvedModelPaths` — Paths and pack profile returned by `resolveAlignmentOnnxPath`.
- `AlignmentModelProfile`, `AlignmentPackProfileId`, `RomanizerId` — The resolved pack profile, the profile identifier, and the transcript normalization identifier in that profile.
- `AlignmentAccurateModelConfig` — Auto or custom model configuration for accurate alignment.
- `AlignmentAccurateSegmentationConfig`, `AlignmentVadSegmentationConfig` — Segmentation configuration for accurate and VAD alignment.
- `OrchestrationCancelledError` — The `AbortError` recognized by `isOrchestrationCancelledError` with code `ORCHESTRATION_CANCELLED`.

## Error codes

- Import `AlignmentErrorCode` as a type from `react-native-sherpa-onnx/alignment` for the corresponding code strings.

Offline alignment requires mono PCM. A multi-channel buffer rejects with `AUDIO_INVALID_ARGUMENT`. If the file backing an offline audio buffer changes before a slice is read, both segmented strategies propagate `AUDIO_BUFFER_SOURCE_MODIFIED`.

| Code | Meaning |
| --- | --- |
| `ALIGNMENT_BUFFER_NOT_FOUND` | Text or audio buffer id not found, including an offline PCM buffer released before an accurate read. |
| `ALIGNMENT_PROVIDER_FAILED` | Thrown by `createAlignment`: no provider of `model.provider` could create the model (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them). Thrown by a call: a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a `model.provider` list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `ALIGNMENT_INIT_FAILED` | Thrown by `createAlignment`: the model could not be found, detected or created and the last attempt was `cpu` (or none was made), or the vocabulary it was given is unreadable or not usable; `error.userInfo.attempts` lists the attempts (empty when none was made) |
| `ALIGNMENT_DESTROYED` | A call on an engine after `engine.destroy()` (rejected in JS, before any native call) |
| `ALIGNMENT_INSTANCE_NOT_FOUND` | No usable engine for this id: an unknown id, or an engine whose re-init failed (the same on both platforms). An `accurate` call on an engine created without a model is `ALIGNMENT_MODEL_MISSING`, not this code. A method of an engine object after its own `destroy()` throws `ALIGNMENT_DESTROYED` in JS instead (no native call). |
| `ALIGNMENT_INSTANCE_BUSY` | An init of the same id is already running, or the engine is still used by a native call that did not end within the wait. Only an init answers it; `engine.destroy()` never does |
| `PROVIDER_INVALID_REQUEST` | The `model.provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `ALIGNMENT_BUFFER_KIND_MISMATCH` | expected `txt_off_*` (text) or `off_*` (audio), wrong kind |
| `ALIGNMENT_BUFFER_EMPTY` | text buffer empty or not populated, or audio buffer has no samples |
| `SEGMENT_INVALID_ARGUMENT` | invalid or missing `segmentOutBufferId` |
| `SEGMENT_BUFFER_NOT_FOUND` | output segment buffer id not found |
| `SEGMENT_BUFFER_KIND_MISMATCH` | expected `seg_off_*` output buffer |
| `SEGMENT_INVALID_STATE` | output segment buffer already populated (checked before the run) |
| `ALIGNMENT_MODEL_MISSING` | an `accurate` call on an engine created without `model`; also `createAlignment` when `model.modelSource` resolves to an empty folder |
| `ALIGNMENT_DESTROY_FAILED` | The native release failed unexpectedly. On both platforms, a destroy that runs out of memory rejects with `ALIGNMENT_OUT_OF_MEMORY`. |
| `ALIGNMENT_CHUNKS_MISSING` | Estimated mode without `segmentSampleCounts` or `chunks.segmentSampleCounts` |
| `ALIGNMENT_ASR_HYPOTHESIS_MISSING_TIMESTAMPS` | ASR-mediated strategy requires timestamped hypothesis tokens |
| `ALIGNMENT_LINKER_NO_MAPPING` | `asrMediated` linker produced no usable mapping units |
| `ALIGNMENT_FORCED_CTC_STUCK` | `chunkedForcedCtc` had no progress on three consecutive anchors |
| `ALIGNMENT_NATIVE_UNKNOWN` | Unknown native error shape or unsupported granularity passed directly to a native PCM alignment call. |
| `ORCHESTRATION_CANCELLED` | `signal` aborted; `name` is `'AbortError'` |
| `ALIGNMENT_OUT_OF_MEMORY` | Not enough memory for offline alignment (a call), or for the model (`createAlignment`, with `error.userInfo.attempts`); native message suggests smaller chunks / streaming-friendly pipelines and points to [segmentation-engine.md](./segmentation-engine.md). |
| `ALIGNMENT_ANCHOR_OUT_OF_RANGE` | Invalid PCM slice bounds, an anchor outside an existing offline audio buffer, or a slice sample rate that differs from the buffer. |
| `ALIGNMENT_ASR_HYPOTHESIS_MISSING` | `mappingStrategy: asr_mediated` without `segmentation.asr.hypothesisTextBuffer`. |
| `ALIGNMENT_DETECT_FAILED` | `detectAlignmentModel`: native model detection failed. |
| `ALIGNMENT_FAILED` | A run failed in a way no more specific code covers (also an invalid option reported by the native parser). |
| `ALIGNMENT_FORCED_CTC_FAILED` | The native forced-CTC pass failed (for example an empty window text). |
| `ALIGNMENT_GRANULARITY_INVALID` | `granularity` is not one of the supported values. |
| `ALIGNMENT_INVALID_ARGUMENT` | An option is out of range, of the wrong type or inconsistent (for example a `numThreads` that is not a whole number, `modelType` or `quantization` without a model folder, `segmentation` malformed), a custom config value is invalid, or the instance id is blank. |
| `ALIGNMENT_LINKER_FAILED` | Building the segment link map of an accurate alignment failed. |
| `ALIGNMENT_LINKER_INPUT_INVALID` | The linker input is invalid (for example an anchor segment buffer without a speech segment). |
| `ALIGNMENT_MODEL_LOAD_FAILED` | `resolveAlignmentOnnxPath`: the custom model path is missing after validation, or the model folder holds no usable model. `createAlignment` never rejects with it (see `ALIGNMENT_INIT_FAILED`). |
| `ALIGNMENT_MODEL_PATH_INVALID` | The custom model path or `modelType` is invalid (a custom model needs `modelType: 'wav2vec2'`), or `model.modelSource` is not a valid concrete `FileSource`: a known kind with its required fields (`fs` and `app` a non-empty `path`, `app` a known `base`, `contentUri` / `securityScoped` a non-empty `uri`, `pad` a `packName` and a `path`); `kind: 'auto'` is rejected. |
| `ALIGNMENT_NATIVE_ACCURATE_FAILED` | The native accurate-alignment call failed (for example a null argument). |

## Use case examples

<details>
<summary>Segmented accurate alignment with anchor mapping (`chunked_forced_ctc`)</summary>

Use alignment `mode: 'accurate'` with segmentation `mode: 'auto'` and anchor segments to avoid one giant forced-alignment pass on long files.

```ts
import { createAlignment } from 'react-native-sherpa-onnx/alignment';
import { createStreamingVad } from 'react-native-sherpa-onnx/vad';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createOfflineTextBufferFromText,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import {
  createEmptyOfflineSegmentBuffer,
  releasePipelineSegmentBuffer,
} from 'react-native-sherpa-onnx/segmentbuffer';

const audio = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/audio.wav' });
const transcript = await createOfflineTextBufferFromText('long transcript text ...');
const vadAnchors = await createEmptyOfflineSegmentBuffer({ sourceAudioBufferId: audio });
const alignedOut = await createEmptyOfflineSegmentBuffer({ sourceAudioBufferId: audio });

const vad = await createStreamingVad({
  modelSource: { kind: 'fs', path: '/path/to/vad-model' },
  modelType: 'auto',
  sampleRate: 16000,
});

try {
  await vad.process({ audioIn: audio, segmentOut: vadAnchors, options: {} });

  const alignment = await createAlignment({
    model: { modelSource: { kind: 'fs', path: '/path/to/wav2vec2-alignment-model' } },
  });
  await alignment.alignTextToAudio(transcript, audio, alignedOut, {
    mode: 'accurate',
    granularity: 'word',
    segmentation: {
      mode: 'auto',
      anchorSegmentBuffer: vadAnchors,
      mappingStrategy: 'chunked_forced_ctc',
    },
  });
  await alignment.destroy();
} finally {
  await vad.destroy();
  await releasePipelineTextBuffer(transcript);
  await releasePipelineSegmentBuffer(vadAnchors);
  await releasePipelineSegmentBuffer(alignedOut);
  await releasePipelineAudioBuffer(audio);
}
```

See [segmentation-engine.md](segmentation-engine.md) for segmentation behavior and [memory-and-models.md](memory-and-models.md) for OOM planning.

</details>

<details>
<summary>Proportional alignment for a short clip</summary>

Use `mode: 'proportional'` when you need fast word/char timing without loading a forced-alignment model.

```ts
import { createAlignment } from 'react-native-sherpa-onnx/alignment';
import { createOfflineAudioBufferFromFile, releasePipelineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';
import { createOfflineTextBufferFromText, releasePipelineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';
import { createEmptyOfflineSegmentBuffer, getOfflineSegmentBufferSegments, releasePipelineSegmentBuffer } from 'react-native-sherpa-onnx/segmentbuffer';

const audio = await createOfflineAudioBufferFromFile({ kind: 'fs', path: '/path/to/clip.wav' });
const text = await createOfflineTextBufferFromText('hello world from alignment');
const out = await createEmptyOfflineSegmentBuffer({ sourceAudioBufferId: audio });
const engine = await createAlignment(); // no model needed
await engine.alignTextToAudio(text, audio, out, { mode: 'proportional', granularity: 'word' });
const segs = await getOfflineSegmentBufferSegments(out, 0, 256);
console.log(segs.map((s) => ({ text: s.payload?.text, start: s.startSample, end: s.endSample })));
await engine.destroy();
await releasePipelineSegmentBuffer(out);
await releasePipelineTextBuffer(text);
await releasePipelineAudioBuffer(audio);
```

</details>

<details>
<summary>ASR-mediated accurate alignment</summary>

Transcribe first, then align the resulting text buffer to audio in `accurate` mode so timings follow the ASR hypothesis.

```ts
import { createStt } from 'react-native-sherpa-onnx/stt';
import { createAlignment } from 'react-native-sherpa-onnx/alignment';
import { createEmptyOfflineTextBuffer, releasePipelineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';
import { createEmptyOfflineSegmentBuffer, releasePipelineSegmentBuffer } from 'react-native-sherpa-onnx/segmentbuffer';

const stt = await createStt({ modelSource: { kind: 'fs', path: '/path/to/whisper' }, modelType: 'whisper' });
const hypothesis = await createEmptyOfflineTextBuffer();
await stt.transcribe(audio, hypothesis);

const alignedOut = await createEmptyOfflineSegmentBuffer({ sourceAudioBufferId: audio });
const alignment = await createAlignment({
  model: { modelSource: { kind: 'fs', path: '/path/to/wav2vec2-alignment-model' } },
});
await alignment.alignTextToAudio(hypothesis, audio, alignedOut, {
  mode: 'accurate',
  granularity: 'word',
});
await alignment.destroy();
await stt.destroy();
await releasePipelineSegmentBuffer(alignedOut);
await releasePipelineTextBuffer(hypothesis);
```

</details>

## FAQ

### What does OOM look like?

Native OOM is passed through as `ALIGNMENT_OUT_OF_MEMORY`. The SDK does not add extra guardrail warnings or hidden fallback behavior.

## Example app


| ![Alignment timing modes: proportional, estimated, accurate and vad cards](./images/example/alignment_1.png) | ![Alignment shared inputs: example or own audio and a reference transcript](./images/example/alignment_2.png) | ![Alignment result: pipeline I/O, write result, segments and derived subtitles](./images/example/alignment_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Offline alignment screen — left: the four timing mode cards (proportional, estimated, accurate, vad) with their granularities; middle: the shared inputs, an audio source choice and the reference transcript field; right: the result with pipeline buffer ids, write result, alignment segments and derived subtitles.*


The monorepo example exposes **Alignment** (`example/src/screens/generate-timestamp/GenerateTimestampScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#alignment-subtitlestimestamps).

---

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
