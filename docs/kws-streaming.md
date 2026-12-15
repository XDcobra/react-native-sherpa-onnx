# Streaming Keyword Spotting (KWS)

## Introduction

On-device **open-vocabulary keyword spotting** (wake-word / customized keywords) with a **pipeline-first** API. Each detected keyword commits a text segment with the keyword label to the output buffer.

Import path: **`react-native-sherpa-onnx/kws`**.

**Naming in this doc:** **`engine`** = `KwsEngine`; **`pipeline`** = handle from `engine.spot(...)`.

KWS is **streaming-only** in this SDK:

- There is **no** offline/batch `spot(OfflineAudioBuffer)` API.
- Use dedicated **`kws-models`** packs (encoder + decoder + joiner + `tokens.txt` + `keywords.txt`). Do **not** point KWS at arbitrary streaming STT zipformer packs.
- Hits are keyword labels, not a full transcript. For continuous speech recognition see [Streaming STT](stt-streaming.md).
- Live → offline audio transfer is for **retention** (archive, later STT/SID) only — never `spot` an offline clip.

Upstream overview: [sherpa-onnx Keyword spotting](https://k2-fsa.github.io/sherpa/onnx/kws/index.html).

## Streaming pipeline system

`spot` starts a **native worker** that drains **`LiveAudioBuffer`** frames, runs the online KeywordSpotter decode loop, and **commits** each hit to **`LiveTextBuffer`**. After a hit the worker **`reset`s** the online stream (upstream requirement). Control uses the returned **`StreamingPipelineHandle`** (`stop` / `flush` / `reset` / `getStatus` / `completed`) — see **[Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)**.

Mic and file paths share the **same** API: feed the live ring with `startMicToLiveAudioBuffer` or `ingestFileToLiveAudioBuffer`.

## Quick start

### 1) Mic wake-word session

```ts
import {
  createKws,
  detectKwsModel,
} from 'react-native-sherpa-onnx/kws';
import {
  createEmptyLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
  startMicToLiveAudioBuffer,
  stopMicToLiveAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
  releasePipelineTextBuffer,
} from 'react-native-sherpa-onnx/textbuffer';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';

const source: FileSource = {
  kind: 'fs',
  path: '/absolute/path/to/sherpa-onnx-kws-zipformer-…',
};

const det = await detectKwsModel(source);
if (!det.success) throw new Error(det.error ?? 'detectKwsModel failed');
if (!det.isStreaming) {
  throw new Error('Detected model is not a streaming KWS pack');
}

const engine = await createKws({
  modelSource: source,
  // Optional: replace pack keywords.txt
  // keywordsPath: { kind: 'fs', path: '/absolute/path/to/my-keywords.txt' },
  keywordsScore: 1.5,
  keywordsThreshold: 0.25,
  numTrailingBlanks: 2,
});

const audioIn = await createEmptyLiveAudioBuffer({
  sampleRate: 16000,
  channelCount: 1,
});

// LiveTextBuffer spooling defaults to on/auto (same as STT). Keep that if you
// later need fullIfSpooled / offline transfer of hit history. For wake
// callbacks only, prefer spooling off to avoid disk I/O on each hit:
const textOut = await createEmptyLiveTextBuffer({
  spooling: { mode: 'off' },
  onSegment: async (e) => {
    const seg = await readLiveTextSegment(e, { includeMeta: true });
    console.log('[kws segment]', seg?.text, seg?.meta);
  },
});

const pipeline = await engine.spot(audioIn, textOut, {
  // Native default chunkSize is 1600 (~100ms @ 16 kHz)
  onKeyword: (e) => {
    console.log('[kws hit]', e.keyword, e.segmentIndex, e.startUs);
  },
});

await startMicToLiveAudioBuffer(audioIn);

// … wait for wake words …

await stopMicToLiveAudioBuffer();
await finalizeLiveAudioBuffer(audioIn);
await pipeline.flush();
await pipeline.completed;

await engine.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

### 2) File / wav via the same streaming API

```ts
import { ingestFileToLiveAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';

const pipeline = await engine.spot(audioIn, textOut, {
  onKeyword: (e) => console.log(e.keyword),
});

await ingestFileToLiveAudioBuffer(audioIn, {
  kind: 'fs',
  path: '/absolute/path/to/sample.wav',
});
await finalizeLiveAudioBuffer(audioIn);
await pipeline.flush();
await pipeline.completed;
```

## Keywords UX

Open vocabulary means you customize **which phrases** fire without retraining weights. Phrases must still be expressible in the pack's **token inventory** (`tokens.txt` / BPE / pinyin units).

### `keywords.txt` line format

Each line is one keyword. Space-separated **tokens**, then optional extras (no space after `:` / `#` / `@`):

```
▁HE LL O ▁WORLD :1.5 #0.35
▁HI ▁GO O G LE :1.0 #0.25
▁HE Y ▁S I RI
小 爱 同 学 :2.0 #0.6 @小爱同学
```

| Suffix | Meaning |
| --- | --- |
| `:score` | Per-keyword boosting score (larger → easier to trigger) |
| `#threshold` | Per-keyword trigger threshold in `[0, 1]` (lower → easier to trigger) |
| `@label` | Human-readable label returned on hit (required for some pinyin token types; **no spaces** in `@label` — use `_`) |

Pack defaults ship a `keywords.txt` next to the ONNX files. Override **per session** with `spot({ keywords })` (safe on OOV — Promise rejection). Optional `keywordsPath` at create is also applied via `createStream` (not via upstream `KeywordSpotter` construction — that path calls `_Exit` on encode failure; see [KNOWN_ISSUES](KNOWN_ISSUES.md)).

### Generating tokens with `text2token`

Use upstream tooling against the pack's `tokens.txt` (and BPE / lexicon when required):

```sh
# After: pip install sherpa-onnx
sherpa-onnx-cli text2token \
  --tokens /path/to/tokens.txt \
  --tokens-type bpe \
  --bpe-model /path/to/bpe.model \
  phrases.txt keywords.txt
```

`--tokens-type` examples: `bpe`, `cjkchar`, `cjkchar+bpe`, `fpinyin`, `ppinyin`, `phone+ppinyin`. Input lines may already carry `:score`, `#threshold`, and `@label`; extras are preserved in the output. Full help and examples: [sherpa-onnx KWS — Keywords file](https://k2-fsa.github.io/sherpa/onnx/kws/index.html).

### Init file vs per-session override (reload without destroy)

| Goal | How | Engine lifecycle |
| --- | --- | --- |
| Default keywords from the pack | Omit overrides; detect uses `<modelDir>/keywords.txt` | — |
| Different keywords file at engine create | `createKws({ keywordsPath })` — body applied on each `spot` via `createStream` (pack `keywords.txt` still used for spotter construction) | Create once; `keywordsPath` is a `FileSource` (a string rejects with `KWS_INVALID_ARGUMENT`) that must resolve to a non-empty file, checked and read before the model is detected (a missing file rejects with `FILEIO_NOT_FOUND`); tokens must match pack `tokens.txt` |
| New phrases for **one** `spot` session | `spot(..., { keywords })` → native `createStream(keywords)` | **Same engine** — no destroy |
| Change phrases **mid** listening | `await pipeline.stop()` then `spot(..., { keywords: next })` again | Same engine |
| Change `keywordsScore` / `keywordsThreshold` / `numTrailingBlanks` | Initialize the instance again (native module level: the same instance id re-inits in place), or `await engine.destroy()` then `createKws` again | Re-init required (init-time config) |

`spot({ keywords })` accepts the **same textual format as a `keywords.txt` body** (one or more lines). Empty / omit → use the keywords file from engine init.

There is **no** separate `engine.reloadKeywords()` API in MVP; the patterns above are the supported UX.

## Tuning

| Option | Where | Default | Notes |
| --- | --- | --- | --- |
| `keywordsScore` | init | `1.5` | Global boost when per-line `:score` is absent |
| `keywordsThreshold` | init | `0.25` | Global threshold when per-line `#threshold` is absent |
| `numTrailingBlanks` | init | `2` | Lower → sooner fire, more false triggers |
| `maxActivePaths` | init | `4` | Beam width |
| `chunkSize` | `spot` | **1600** (~100 ms @ 16 kHz) | Samples per drain from the live ring; smaller → lower wake latency, more wakeups; a value `<= 0` also gives 1600; a value that is not a whole number, or above 30 s of audio, rejects the start with `KWS_INVALID_ARGUMENT` |

### Init option rules

All init options are applied once in native code (`kws/sherpa-onnx-kws-init.h`), identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `keywordsScore` | number, default 1.5; a negative score is valid and passed through as given |
| `keywordsThreshold` | number, default 0.25; passed through as given |
| `numTrailingBlanks` | whole number, default 2 (below 0 = default) |
| `maxActivePaths` | whole number, default 4 (below 1 = default) |
| `numThreads` | whole number, default 1 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `debug` | default false |

An option value that is not usable rejects with `KWS_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, or a value of the wrong type; so does a model path (`encoder`, `decoder`, `joiner`, `tokens`, `keywords`) that is missing, and a `keywordsPath` that is not a `FileSource` or names an empty file. A `keywordsPath` that does not exist rejects with `FILEIO_NOT_FOUND` (other `FILEIO_*` codes for an unusable source); a `contentUri` / `securityScoped` source is copied to a temporary file for the read and the copy is deleted afterwards. The quantization of an auto init is applied by the model detection (`detectKwsModel`) that resolves the model files before the native init; a model that cannot be found or loaded rejects with `KWS_INIT_FAILED`, `KWS_PROVIDER_FAILED` or `KWS_OUT_OF_MEMORY`. Option keys the native side does not know are ignored.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md): the new options are resolved completely first (an invalid option or a model that is not found rejects and leaves the running engine untouched), then the streaming pipeline of the id is stopped, the running uses are drained, the old engine is released and only then the new one is loaded. A call on an id without a usable engine (a failed re-init included) rejects with `KWS_INSTANCE_NOT_FOUND`, the same on both platforms; a second init of the id while one runs, or a drain that does not end within 10 s, rejects with `KWS_INSTANCE_BUSY`. A destroy never waits and is never busy.

**Re-init and destroy while a run is going on.** A re-init or a destroy stops the live pipeline of the id first (it ends as `stopped`). A stream call (`feed`, `flush`, `reset`) has no cancel hook ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a run that is already going on finishes on its engine lease. A destroy resolves at once; a re-init waits for the run (at most 10 s) and rejects with `KWS_INSTANCE_BUSY` when it takes longer, leaving the engine as it was.

## LiveTextBuffer spooling

`textOut` uses normal LiveTextBuffer defaults (**spooling on/auto**), same as STT/VAD. KWS does not override that.

- Keep the default when you want hit history via spool replay / `fullIfSpooled` transfer later.
- For wake-word **callbacks only**, create the buffer with `spooling: { mode: 'off' }` to avoid disk I/O on every hit.

See [textbuffer-streaming.md](textbuffer-streaming.md).

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Audio in** | [`LiveAudioBuffer`](audiobuffer-streaming.md) | Continuous PCM the native worker reads |
| **Text out** | [`LiveTextBuffer`](textbuffer-streaming.md) | One committed text segment per keyword hit |
| **Engine** | `KwsEngine` via `createKws` | `spot(audioIn, textOut)` returns pipeline handle |
| **Pipeline handle** | `StreamingPipelineHandle` | `stop` / `flush` / `reset` / `getStatus` / `completed` |

## Models

| `modelType` | Required files | Custom-init keys |
| --- | --- | --- |
| `transducer` | `encoder*.onnx`, `decoder*.onnx`, `joiner*.onnx`, `tokens.txt`, `keywords.txt` | `encoder`, `decoder`, `joiner`, `tokens`, `keywords` |

Validate category: **`kws`**. Online zipformer2-style KWS packs (folder name with `kws` or root `keywords.txt`). Detection: [model-detect.md](model-detect.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Kws`).

## API reference

All signatures below are exported from `react-native-sherpa-onnx/kws`.

### `detectKwsModel(source, options?)`

File-based detection **without** initializing the engine. Prefer when you know the folder is a KWS pack. Unified `detectModel` also claims **`kws` before `stt`** so keyword packs are not stolen as ASR — see [model-detect.md](model-detect.md#unified-detector-order).

```ts
function detectKwsModel(
  source: FileSource,
  options?: {
    assetName?: string;
    modelType?: KwsModelType;
    quantization?: QuantizationPreference;
  }
): Promise<KwsDetectModelResult>;
```

```ts
const det = await detectKwsModel({
  kind: 'fs',
  path: '/absolute/path/to/kws-pack',
});
console.log(det.success, det.isStreaming, det.paths?.keywords);
```

### `createKws(options)`

Creates a `KwsEngine`. Init modes: **`auto`** (default — `modelSource` + optional `quantization`) or **`custom`** (`initMode: 'custom'` + `modelType: 'transducer'` + `customConfig`). Shared tuning: `keywordsScore`, `keywordsThreshold`, `numTrailingBlanks`, `maxActivePaths`, `numThreads`, `provider`, `debug`.

```ts
function createKws(
  options: KwsInitializeOptions
): Promise<KwsEngine>;
```

```ts
const engine = await createKws({
  modelSource: { kind: 'fs', path: '/absolute/path/to/kws-pack' },
  keywordsPath: { kind: 'fs', path: '/absolute/path/to/keywords.txt' }, // optional, a FileSource
  keywordsScore: 1.5,
  keywordsThreshold: 0.25,
  numTrailingBlanks: 2,
  maxActivePaths: 4,
});
```

### `engine.spot(audioIn, textOut, options?)`

Starts real streaming keyword spotting. Reads continuously from `audioIn`, commits hits to `textOut`, and returns a shared streaming pipeline handle (`stop` / `flush` / `reset` / `completed`). Only **one** active pipeline per engine at a time; a second `spot` rejects with `KWS_PIPELINE_ALREADY_RUNNING`. `completed` resolves with `reason: 'outputFinalized'` when `textOut` is finalized while the pipeline runs.

```ts
spot(
  audioIn: LiveAudioBufferIdSource,
  textOut: LiveTextBufferIdSource,
  options?: KwsPipelineOptions
): Promise<StreamingPipelineHandle & { instanceId: string }>;
```

```ts
const pipeline = await engine.spot(audioIn, textOut, {
  chunkSize: 1600,
  keywords: '▁HE Y ▁S I RI :1.5 #0.25',
  onKeyword: (e) => console.log(e.keyword),
});
```

### `engine.destroy()`

Releases the native KeywordSpotter. A destroy never waits and is never busy: the id is gone at once (a native call on it rejects with `KWS_INSTANCE_NOT_FOUND`; a method of the destroyed engine object throws `KWS_DESTROYED` in JS), the active pipeline ends as `stopped`, and the engine is released when its last running use ends. Idempotent; destroying an unknown id resolves.

```ts
destroy(): Promise<void>;
```

```ts
await engine.destroy();
```

---

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Mic / file ingest | `LiveAudioBuffer` (`live_*`) | Continuous audio for `spot(...)`. |
| Keyword list | Init / `createKws` options | Labels become committed LiveText. |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Keyword events | `LiveTextBuffer` (`txt_live_*`) | Commits with `meta.source: 'kws_stream'`. |
| App wake / routing | `onKeyword` / `onSegment` | Prefer callbacks over polling. |

```mermaid
flowchart LR
  A[LiveAudioBuffer] --> B["createKws().spot"]
  B --> C[LiveTextBuffer]
  C --> D[onKeyword / UI]
```

Shared lifecycle: [streaming-pipelines-overview.md](streaming-pipelines-overview.md).

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onKeyword` | `KeywordDetection` | keyword detected in audio stream | feature callback — already includes keyword / tokens (no buffer pull) |
| `onSegment` | `LiveTextBufferSegmentEvent` (notify scalars) | committed text segment on `textOut` | raw live-text commit; **no text/`meta` on the event** — pull with `readLiveTextSegment`; filter `meta.source` if other writers share the buffer |

Prefer **callbacks**, not polling. `onKeyword` is convenience over the same commit as `onSegment` — use either or both.

`onKeyword` already materializes the product fields. Raw buffer `onSegment` is **notify + pull**. Canonical detail: [textbuffer-streaming — Committed text segments](textbuffer-streaming.md#committed-text-segments-onsegment-no-polling).

Committed segment text is the keyword **label**. `KeywordDetection` also exposes `tokens`, `timestampsUs`, and optional `startUs` (usually present on **iOS** via sherpa C-API `start_time`; usually **omitted on Android** because the Kotlin `KeywordSpotterResult` has no start-time field).

```ts
import {
  createEmptyLiveTextBuffer,
  readLiveTextSegment,
} from 'react-native-sherpa-onnx/textbuffer';

const textOut = await createEmptyLiveTextBuffer({
  spooling: { mode: 'off' },
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`committed #${e.segmentIndex}`, `total=${e.totalSegments}`);

    // only when you need richness (keyword label / meta):
    const seg = await readLiveTextSegment(e, { includeMeta: true });
    if (seg?.meta?.source !== 'kws_stream') return;
    console.log('[onSegment]', seg.text, seg.meta);
  },
});

const pipeline = await engine.spot(audioIn, textOut, {
  // feature callback — already includes keyword (no pull):
  onKeyword: (e) => {
    console.log('[onKeyword]', e.keyword, e.segmentIndex, e.startUs);
  },
});
```

---

## Types

### Core KWS types (`react-native-sherpa-onnx/kws`)

| Type | Description |
| --- | --- |
| `KwsModelType` | `KwsConcreteModelType \| 'auto'` |
| `KwsConcreteModelType` | `'transducer'` |
| `KwsDetectOptions` | Options for `detectKwsModel` (`assetName?`, `modelType?`, `quantization?`) |
| `KwsDetectModelResult` | Return of `detectKwsModel()` (`success`, `error?`, `isStreaming`, `paths`, `quantization`, …) |
| `KwsInitializeOptions` | Discriminated union: `KwsAutoInitializeOptions \| KwsCustomInitializeOptions` |
| `KwsInitializeOptionsShared` | Shared fields: `keywordsPath?`, `keywordsScore?`, `keywordsThreshold?`, `numTrailingBlanks?`, `maxActivePaths?`, `numThreads?`, `provider?`, `debug?` |
| `KwsAutoInitializeOptions` | Auto mode: `modelSource`, optional `quantization` |
| `KwsCustomInitializeOptions` | Custom mode: `initMode: 'custom'`, `modelType: 'transducer'`, `customConfig: KwsCustomConfig` |
| `KwsPipelineOptions` | `chunkSize?`, `keywords?`, `onKeyword?` |
| `KeywordDetection` | `{ keyword: string; tokens: string[]; timestampsUs: number[]; startUs?: number }` |
| `KwsEngine` | `spot`, `destroy`, readonly `instanceId` |
| `KwsCustomConfig` | `{ encoder, decoder, joiner, tokens, keywords }` — all `FileSource` |
| `KwsCustomPathKey` | `'encoder' \| 'decoder' \| 'joiner' \| 'tokens' \| 'keywords'` |
| `KwsErrorCode` | The `KWS_*` code constants (`INVALID_ARGUMENT`, `INSTANCE_NOT_FOUND`, `INSTANCE_BUSY`, ...) |
| `KwsDetectedPaths` | Paths resolved by native detection (encoder, decoder, joiner, tokens, keywords) |

### Related buffer types

| Type | Description |
| --- | --- |
| `LiveAudioBufferIdSource` | Live audio ref or handle passed to `spot` |
| `LiveTextBufferIdSource` | Live text buffer ref or handle for keyword hits |
| `StreamingPipelineHandle` | Shared pipeline handle (`stop`, `flush`, `reset`, `getStatus`, `completed`) |

See [audiobuffer-streaming.md](audiobuffer-streaming.md) · [textbuffer-streaming.md](textbuffer-streaming.md) · [streaming-pipelines-overview.md](streaming-pipelines-overview.md).

---

## Error codes

| Code | Typical reason |
| --- | --- |
| `KWS_INVALID_ARGUMENT` | A blank `instanceId`, an init option that is not usable (wrong type, not whole, not finite, a required model path missing), custom config / keywords override malformed or not a `FileSource` |
| `KWS_INSTANCE_NOT_FOUND` | No usable engine for the `instanceId`: never initialized, destroyed natively, or its re-init failed (also when that happens while a pipeline starts; `getStatus()` carries it as `errorCode` in that case). A running pipeline whose engine is destroyed or re-initialized ends quietly with completion reason `stopped`. A method of an engine object after its own `destroy()` throws `KWS_DESTROYED` in JS instead (no native call). |
| `KWS_INSTANCE_BUSY` | An init of the same instance id already runs, or a running use of its engine did not end within the wait of a re-init; the engine is unchanged and still usable, try again later. A destroy is never busy. |
| `KWS_INIT_FAILED` | Native keyword spotter init failed (model files that cannot be found or loaded, or an engine problem). `error.userInfo.attempts` lists the attempts made (empty when the call failed before the first one). |
| `KWS_PROVIDER_FAILED` | No provider of the request could create the engine (`error.userInfo.phase: 'init'`: every attempt failed and the last one was not `cpu`; `attempts` lists them), or a run failed on a provider other than cpu (`phase: 'run'`). `error.userInfo.provider` names it; create the engine again with a list that ends in `'cpu'` (see [execution-providers.md](execution-providers.md#errors-module_provider_failed)) |
| `PROVIDER_INVALID_REQUEST` | The `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `KWS_DESTROYED` | A method was called after `destroy()`. |
| `KWS_OUT_OF_MEMORY` | A native allocation failed (`std::bad_alloc`) while loading the model, creating the keyword stream or running the pipeline; for a running pipeline it stops and `getStatus()` carries it as `errorCode` |
| `KWS_BUFFER_NOT_FOUND` | Input live audio or output live text buffer id is unknown or released |
| `KWS_BUFFER_KIND_MISMATCH` | A buffer id names a buffer of another kind |
| `KWS_BUFFER_NOT_RECORDING` | The input or output live buffer is already finalized |
| `KWS_SAMPLE_RATE_MISMATCH` | The input live audio buffer's sample rate differs from the spotter's |
| `KWS_PIPELINE_ALREADY_RUNNING` | A pipeline already runs on this instance; a second start is rejected |
| `AUDIO_BUFFER_INVALIDATED` | The input live audio buffer was moved into an offline buffer before the pipeline could start; the start rejects and nothing runs. `completed` rejects with it too when the input is released while it still records (the pipeline ends instead of waiting). |
| `PIPELINE_NOT_FOUND` | Unknown pipeline handle id. A pipeline that already completed or stopped answers stop, flush and status (final state) as a no-op; reset rejects with `PIPELINE_NOT_RUNNING`; flush and reset reject with the error code of a pipeline that failed |
| `KWS_INTERNAL_ERROR` | Fatal pipeline worker exception; `completed` rejects with this `code`. |
| `PIPELINE_FAILED` | The pipeline could not be started; also the `completed` fallback when native sends no code. |
| `KWS_DESTROY_FAILED` | The native release (`destroy`) failed unexpectedly (Android only: the iOS release always resolves). |
| `KWS_DETECT_FAILED` | `detectKwsModel`: native model detection failed. |

Additional `FILEIO_*` / detect errors can occur during model path resolution before native init, and for `keywordsPath` (`FILEIO_NOT_FOUND` when the file is missing) before the model is detected.

## Troubleshooting

| Symptom | Likely cause | What to try |
| --- | --- | --- |
| Detect fails / "not KWS" | STT zipformer pack without KWS layout / `keywords.txt` | Use a `kws-models` release asset; prefer `detectKwsModel` |
| Unified detect returns STT | Pack lacks KWS cues | Ensure folder name contains `kws` or root `keywords.txt`; KWS runs **before** STT in unified order when it matches |
| No hits | Threshold / score / trailing blanks too strict; wrong tokens | Lower `#threshold` / `keywordsThreshold`; raise `:score`; lower `numTrailingBlanks`; regenerate tokens with the pack's `tokens.txt` |
| Slow wake | Large `chunkSize` | Use default `1600` or smaller |
| Invalid override | Empty / wrong `spot({ keywords })` string | Pass `keywords.txt`-format lines; omit to use init file |
| Unexpected disk I/O | LiveTextBuffer spooling on | `createEmptyLiveTextBuffer({ spooling: { mode: 'off' } })` for callback-only |

## Use case examples

<details>
<summary>Wake-word hits while the mic is still open</summary>

`onKeyword` fires as soon as a hit is decoded — you can react in the UI without awaiting `pipeline.completed`.

```ts
import { createKws } from 'react-native-sherpa-onnx/kws';
import {
  createEmptyLiveAudioBuffer,
  startMicToLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import { createEmptyLiveTextBuffer, releasePipelineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';

const engine = await createKws({
  modelSource: { kind: 'fs', path: '/path/to/kws-models' },
});
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const textOut = await createEmptyLiveTextBuffer({ maxSegments: 256, spooling: { mode: 'off' } });

const pipeline = await engine.spot(audioIn, textOut, {
  chunkSize: 1600,
  onKeyword: (hit) => console.log('wake:', hit.keyword, hit.timestampsUs),
});
const mic = await startMicToLiveAudioBuffer(audioIn);

// Hits can arrive here while mic is still running
await new Promise((r) => setTimeout(r, 30_000));

await mic.stop();
await finalizeLiveAudioBuffer(audioIn);
await pipeline.flush();
await pipeline.completed;

await engine.destroy();
await releasePipelineTextBuffer(textOut);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>File ingest with live keyword HUD updates</summary>

Start spotting, then ingest a WAV. Keyword callbacks update the HUD while ingest and decode overlap; await completion only after ingest finishes.

```ts
import { createKws } from 'react-native-sherpa-onnx/kws';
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

const engine = await createKws({
  modelSource: { kind: 'fs', path: '/path/to/kws-models' },
});
const audioIn = await createEmptyLiveAudioBuffer({ sampleRate: 16000, channelCount: 1 });
const hits = await createEmptyLiveTextBuffer({
  maxSegments: 128,
  onSegment: async (e) => {
    // cheap: enough for UI timing / count
    console.log(`hit #${e.segmentIndex}`);
    // only when you need richness:
    const seg = await readLiveTextSegment(e);
    console.log('hit segment:', seg?.text);
  },
});

const pipeline = await engine.spot(audioIn, hits, {
  onKeyword: (h) => console.log('HUD', h.keyword),
});
const ingest = await ingestFileToLiveAudioBuffer(audioIn, { kind: 'fs', path: '/path/to/utterance.wav' });

await ingest.done;
await finalizeLiveAudioBuffer(audioIn);
await pipeline.flush();
await pipeline.completed;

await engine.destroy();
await releasePipelineTextBuffer(hits);
await releasePipelineAudioBuffer(audioIn);
```

</details>

<details>
<summary>Graceful stop: finalize audio, then await `completed`</summary>

Prefer finalize + flush over an abrupt `stop` when you want the last buffered frames scored for keywords.

```ts
await mic.stop();
await finalizeLiveAudioBuffer(audioIn);
await pipeline.flush();
const completion = await pipeline.completed;
console.log('chunks', completion.chunksProcessed, 'hits written', completion.unitsWritten);
await engine.destroy();
```

</details>

## Example app


| ![KWS: model pack choices and tuning values with Init engine button](./images/example/kws_1.png) | ![KWS: example audio choice, chunkSize options and editable keywords](./images/example/kws_2.png) | ![KWS: spot session controls, last keyword and hit event log](./images/example/kws_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Keyword spotting screen — left: the model pack choices with the tuning fields and the Init engine button; middle: the example audio list, the chunkSize choice and the keywords text with Load keywords.txt; right: the spot session controls, the last keyword and the hits with the event log.*


The monorepo example exposes **Keyword spotting** (`example/src/screens/kws/KeywordSpottingScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#keyword-spotting-streaming).

---

## See also

- Example app: **Keyword Spotting** screen (`example/src/screens/kws/`) — developer lab for pack init, keywords textarea / `keywordsPath`, mic + file ingest, hit HUD, unload-while-running
- [Streaming pipelines — shared lifecycle](streaming-pipelines-overview.md)
- [Live audio buffers](audiobuffer-streaming.md) — mic, ingest, finalize
- [Live text buffers](textbuffer-streaming.md) — segments, spooling
- [Model setup](model-setup.md) — `FileSource`, folder layouts
- [Model detection](model-detect.md) — `detectKwsModel`, unified order
- [Download manager](download-manager.md) — `ModelCategory.Kws` → `kws-models`
- [Streaming STT](stt-streaming.md) — full transcription (different feature)
- Upstream: [Keyword spotting](https://k2-fsa.github.io/sherpa/onnx/kws/index.html) · [Pretrained KWS models](https://k2-fsa.github.io/sherpa/onnx/kws/pretrained_models/index.html)

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
