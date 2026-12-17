# Model detection & initialization

Inspect model folders, validate required files, and choose how to pass paths to engines — **without loading weights**.

| Doc | Question it answers |
| --- | --- |
| [model-setup.md](model-setup.md) | Where is my model? How do I build a `FileSource`? |
| **This page** | What type is this? Is it valid? Auto or custom init? |
| [model-languages.md](model-languages.md) | Language codes for pickers / `modelOptions` |

**Import:** `react-native-sherpa-onnx/detect` (unified) · feature packages (`/stt`, `/tts`, `/vad`, …) for feature-specific detect

---

## Table of contents

- [Why detection exists](#why-detection-exists)
- [Quick start](#quick-start)
- [Unified vs feature-specific detection](#unified-vs-feature-specific-detection)
- [Init modes: auto vs custom](#init-modes-auto-vs-custom)
- [Custom path validation](#custom-path-validation)
- [Quantization preference](#quantization-preference)
- [Required files per feature](#required-files-per-feature)
- [Unified detector order](#unified-detector-order)
- [QNN and ModelCategory](#qnn-and-modelcategory)
- [API reference](#api-reference)
- [Feature-specific detect APIs](#feature-specific-detect-apis)
- [See also](#see-also)

---

## Why detection exists

`detect*Model` functions answer three questions **before** you pay for engine init:

1. **What model family is this?** (`modelType` — e.g. `whisper`, `vits`, `silero_vad`)
2. **Are the required files present?** (`success` / `error`, missing-file messages)
3. **What else can I show in UI?** (languages, quantization, streaming hint, lexicon list)

```mermaid
flowchart LR
  folder["Model folder\nFileSource"]
  detect["detectSttModel\n(cheap preflight)"]
  init["createStt\n(loads weights)"]

  folder --> detect
  detect -->|"success: true"| init
  detect -->|"success: false"| error["Show error\nno allocation"]
```

| | Detection | Engine init |
| --- | --- | --- |
| Loads ONNX weights | **No** | Yes |
| Allocates recognizer / TTS / VAD runtime | **No** | Yes |
| Speed | Fast (file scan + validate) | Slow (ORT session creation) |
| Returns | `modelType`, `success`, `error`, `paths` | Live engine handle |
| When to skip | Single known-good bundled pack | Model pickers, downloads, diagnostics |

> [!NOTE]
> **`createStt({ modelType: 'auto' })` runs the same native auto-selection internally.** You do not *need* a separate detect call for init to work. Use detect when you want to **validate early**, build a model picker, or show errors before allocation.

---

## Quick start

### 1) Preflight before STT init

```typescript
import { bundledModelFileSource } from 'react-native-sherpa-onnx/utils';
import { detectSttModel, createStt } from 'react-native-sherpa-onnx/stt';

const modelSource = bundledModelFileSource('models/sherpa-onnx-whisper-tiny-en');

const det = await detectSttModel(modelSource);
if (!det.success) throw new Error(det.error ?? 'STT pack invalid');

// Prefer modelType: 'auto' on create — same native selection path
const stt = await createStt({ modelSource, modelType: 'auto' });
```

### 2) Catalog row — unknown category

```typescript
import { detectModel } from 'react-native-sherpa-onnx/detect';

const result = await detectModel({
  kind: 'fs',
  path: '/absolute/path/to/extracted-model-dir',
});

if (result.matched) {
  console.log(result.category, result.modelType, result.languages);
}
```

### 3) Custom init — skip folder detection

```typescript
import { createStt } from 'react-native-sherpa-onnx/stt';

const stt = await createStt({
  initMode: 'custom',
  modelType: 'transducer',
  customConfig: {
    encoder: { kind: 'fs', path: '/data/models/encoder.onnx' },
    decoder: { kind: 'fs', path: '/data/models/decoder.onnx' },
    joiner: { kind: 'fs', path: '/data/models/joiner.onnx' },
    tokens: { kind: 'fs', path: '/data/models/tokens.txt' },
  },
});
```

No `detectSttModel` call — validation runs via native `validateCustomModelPaths`. See [Init modes](#init-modes-auto-vs-custom).

### 4) Batch scan for a model library

```typescript
import { detectModelsBatch, detectModelResultMatchesCategory } from 'react-native-sherpa-onnx/detect';
import { ModelCategory } from 'react-native-sherpa-onnx/download';

const results = await detectModelsBatch(
  [
    { kind: 'fs', path: '/data/models/pack-a' },
    { assetName: 'vits-piper-en_US-lessac-medium' },
  ],
  { concurrency: 8 }
);

results.forEach((r, i) => {
  if (r.matched && detectModelResultMatchesCategory(ModelCategory.Stt, r)) {
    console.log('STT pack', i, r.modelType);
  }
});
```

---

## Unified vs feature-specific detection

Two API layers — same native detectors, different JS payloads.

| | Unified (`detect`) | Feature-specific (`detectSttModel`, …) |
| --- | --- | --- |
| **Import** | `react-native-sherpa-onnx/detect` | Feature package (`/stt`, `/tts`, …) |
| **Input** | `FileSource` or `{ assetName }` | `FileSource` |
| **Output** | Compact: `category`, `modelType`, `languages`, `quantization`, `isStreaming` | `success`, `isStreaming`, `detectedModels` and optional `modelType`, `error`, `paths`, `detectionSources` and model metadata |
| **Validates required files** | No (category/type only) | **Yes** |
| **Best for** | Model library UX, batch scans, HF catalog hints | Before `create*` / per-call init when you know the feature |

| Scenario | Use |
| --- | --- |
| "What is this download?" (category unknown) | `detectModel` |
| Scan many folders (catalog, author validation) | `detectModelsBatch` |
| Filter STT vs QNN in a unified result | `detectModelResultMatchesCategory` |
| Before `createStt` with required-file checks | `detectSttModel` |
| Before `createTts` with lexicon metadata | `detectTtsModel` |
| VAD / punctuation / enhancement / alignment init | Matching `detect*Model` on the feature package |

Unified detection tries domains in fixed order (first hit wins) — see [Unified detector order](#unified-detector-order). When you **know** the target feature, prefer that feature's `detect*Model` so validation and `paths` match engine init exactly.

---

## Init modes: auto vs custom

Every engine that loads model weights accepts one of two init modes. Policy-level features (alignment accurate, segmentation `speech_vad_model`) follow the same pattern on their options object — no persistent engine init.

```mermaid
flowchart TD
  call["createStt / createTts / createStreamingVad / …\nor alignTextToAudio / segmentOfflineBuffer policy"]
  branch{initMode?}
  auto["auto (default)\nmodelSource: FileSource folder\n→ detect*Model internally\n→ resolved paths → native init"]
  custom["custom\ninitMode: 'custom'\nmodelType: concrete\n customConfig: FileSource per file\n→ validateCustomModelPaths\n→ resolved paths → native init"]
  native["Native engine / policy"]

  call --> branch
  branch -->|"default / omitted"| auto --> native
  branch -->|"'custom'"| custom --> native
```

### Auto mode (default)

Pass a **folder** as `modelSource` (`FileSource`). The SDK:

1. Resolves `FileSource` → absolute directory ([model-setup.md](model-setup.md))
2. Runs native file scan + type selection (`modelType: 'auto'` or explicit type)
3. Validates required files for the chosen type
4. Loads weights

```typescript
const stt = await createStt({
  modelSource: bundledModelFileSource('models/sherpa-onnx-whisper-tiny-en'),
  modelType: 'auto', // native picks from folder contents
});
```

**Expected folder layout:** one directory with ONNX + sidecar files for one model family. See [Expected folder layouts](model-setup.md#expected-folder-layouts).

Optional **`detect*Model` preflight** before init — same scan, no allocation ([Why detection exists](#why-detection-exists)).

### Custom mode (`initMode: 'custom'`)

Use when files are **not** in one detectable folder — non-standard names, scattered paths, or detection fails but you know the model family.

| Field | Value |
| --- | --- |
| `initMode` | `'custom'` |
| `modelType` | Concrete type (`'transducer'`, `'vits'`, `'silero_vad'`, …) — **not** `'auto'` |
| `customConfig` | One **`FileSource` per required file** (keys match native validate tables) |

Auto-detection is **skipped**. Each `FileSource` is resolved to an absolute path, then native **`validateCustomModelPaths(category, modelType, paths)`** runs (C++ `validate-*.cpp` tables).

```typescript
const vad = await createStreamingVad({
  initMode: 'custom',
  modelType: 'silero_vad',
  customConfig: {
    model: { kind: 'fs', path: '/data/models/silero_vad.onnx' },
  },
  sampleRate: 16000,
});
```

Query path keys for UI forms:

```typescript
import {
  getCustomModelPathRequirements,
  requiredCustomModelPathFieldKeys,
} from 'react-native-sherpa-onnx/detect';

const { fields } = await getCustomModelPathRequirements('stt', 'transducer');
// fields: [{ key: 'encoder', required: true, kind: 'file' }, ...]
const requiredKeys = requiredCustomModelPathFieldKeys({ fields });
```

Path keys per feature: [Required files per feature](#required-files-per-feature) below and each feature doc.

### Init by feature (where custom applies)

| Feature | Init point | Auto field | Custom field |
| --- | --- | --- | --- |
| STT offline | `createStt` | `modelSource` | `customConfig` |
| STT streaming | `createStreamingStt` | `modelSource` | `customConfig` (category `stt_streaming`) |
| TTS | `createTts` | `modelSource` | `customConfig` |
| VAD | `createStreamingVad` | `modelSource` | `customConfig` |
| Enhancement | `createEnhancement` / `createStreamingEnhancement` | `modelSource` | `customConfig` |
| Speaker identification | `createSpeakerIdentification` | `modelSource` | `customConfig` |
| Punctuation offline | `createPunctuation` | `modelSource` | `customConfig` |
| Punctuation streaming | `createStreamingPunctuation` | `modelSource` | `customConfig` |
| Alignment | `createAlignment` (`model`, for `mode: 'accurate'`) | `modelSource` | `customConfig` |
| Segmentation | `segmentOfflineBuffer` / policy (`speech_vad_model`) | `modelPath` | `customConfig` — reuses VAD keys |

No TurboModule `initialize*` entry for segmentation — see [sdk-init-bridge.md](sdk-init-bridge.md).

TypeScript helpers: `src/stt/customConfig.ts`, `src/vad/customConfig.ts`, etc. Runtime truth is native validate tables.

---

## Custom path validation

Native C++ `validate-*.cpp` tables are the single source of truth for which path keys each model type requires.

```typescript
import {
  getCustomModelPathRequirements,
  validateCustomModelPaths,
} from 'react-native-sherpa-onnx/detect';

// 1) Schema for forms / slot pickers
const schema = await getCustomModelPathRequirements('stt', 'transducer');
// { fields: [{ key: 'encoder', required: true, kind: 'file' }, ...] }

// 2) Runtime check on resolved absolute paths
const result = await validateCustomModelPaths('tts', 'vits', {
  ttsModel: '/path/model.onnx',
  tokens: '/path/tokens.txt',
});
if (!result.ok) {
  console.warn(result.error, result.missingRequired);
}
```

| API | Purpose |
| --- | --- |
| `getCustomModelPathRequirements(category, modelType)` | Read-only schema — ordered `fields[]` with `required` and `kind` (`file` \| `dir`) |
| `validateCustomModelPaths(category, modelType, paths)` | Enforces non-empty paths + family-specific rules |

Categories: `stt`, `stt_streaming`, `tts`, `vad`, `enhancement`, `separation`, `punctuation`, `alignment`, `speakerEmbedding`, `kws`, `audioTagging`.

> [!NOTE]
> **`stt_streaming`** keys differ from offline `stt` (e.g. streaming transducer uses `encoder`/`decoder`/`joiner`/`tokens`; offline CTC uses `ctcModel`/`tokens`). Always query the schema for the exact category.

Segmentation `speech_vad_model` custom policy reuses **`vad`** category and key `model` — no separate `src/segment/customConfig.ts`. See [segmentation-engine.md](segmentation-engine.md#custom-model-path-initmode-custom).

Validation checks **non-empty resolved path strings** — not ONNX correctness or on-disk existence at validate time.

---

## Quantization preference

`quantization` (`'int8'`, `'fp32'`, `'fp16'`, ...) is a preference, applied **per file**. For each model role (encoder, decoder, joiner, acoustic model, ...) detection takes the largest file of the requested variant; if that role has no such file it falls back to the largest file of any other variant. A mixed pack (for example a decoder that only ships fp32 and a joiner that only ships int8) therefore still forms a complete set under either preference. Without a preference the largest file of each role wins. The variant of the chosen files is reported in `quantization`.

## Required files per feature

Each feature doc has the full per-`modelType` table. Summary of where to look:

| Feature | Doc | Detect function | Validate category |
| --- | --- | --- | --- |
| STT offline | [stt-offline.md](stt-offline.md#models) | `detectSttModel` | `stt` |
| STT streaming | [stt-streaming.md](stt-streaming.md#models) | `detectSttModel` | `stt_streaming` |
| Keyword spotting | [kws-streaming.md](kws-streaming.md#models) | `detectKwsModel` | `kws` |
| Audio tagging | [audio-tagging-offline.md](audio-tagging-offline.md#models) | `detectAudioTaggingModel` | `audioTagging` |
| TTS | [tts-offline.md](tts-offline.md#models) | `detectTtsModel` | `tts` |
| VAD | [vad-streaming.md](vad-streaming.md#models) | `detectVadModel` | `vad` |
| Enhancement | [enhancement-offline.md](enhancement-offline.md#models) | `detectEnhancementModel` | `enhancement` |
| Separation | [separation-offline.md](separation-offline.md#models) | `detectSeparationModel` | `separation` |
| Speaker identification | [speaker-identification-offline.md](speaker-identification-offline.md#models) | `detectSpeakerEmbeddingModel` | `speakerEmbedding` |
| Punctuation offline | [punctuation-offline.md](punctuation-offline.md#models) | `detectPunctuationModel` | `punctuation` |
| Punctuation streaming | [punctuation-streaming.md](punctuation-streaming.md#models) | `detectPunctuationModel` | `punctuation` |
| Alignment | [alignment-offline.md](alignment-offline.md#models) | `detectAlignmentModel` | `alignment` |
| Segmentation VAD policy | [segmentation-engine.md](segmentation-engine.md#custom-model-path-initmode-custom) | `detectVadModel` (auto) | `vad` (custom) |

**How native detection picks files:** scans the resolved directory recursively, maps filenames to engine roles, lists all matching families in `detectedModels`, then validates the highest-probability one as `modelType`. Same rules as `create*` with `modelType: 'auto'`.

**`modelType` strings:** every model kind has one canonical lower-case string (`tone_ctc`, `3d-speaker`, `silero_vad`, ...). Native code reads a `modelType` input the same way for every feature: surrounding whitespace is ignored, letters are case-insensitive, and a few aliases are accepted (`ctc` for `zipformer_ctc`, `3dspeaker` for `3d-speaker`, the spellings of the OCR families such as `docling` for `doc_vlm`). The `auto` sentinel is read the same way: an empty value, or `auto` in any case with surrounding whitespace. The punctuation engine (offline or streaming) comes from the API you call, not from a `modelType` alias. Results always carry the canonical string, and a type the native side does not know is rejected there (the detect or validate error), not by a second list in Kotlin or Swift.

---

## Unified detector order

Native unified detection (`detectModel` / `detectModelsBatch`) tries domains in this order — **first hit wins**:

```mermaid
flowchart LR
  input["DetectModelInput"] --> tts[TTS]
  tts -->|no match| kws[KWS]
  kws -->|no match| audiotagging[AudioTagging]
  audiotagging -->|no match| stt[STT]
  stt -->|no match| vad[VAD]
  vad -->|no match| punct[Punctuation]
  punct -->|no match| enh[Enhancement]
  enh -->|no match| sep[Separation]
  sep -->|no match| sid[SpeakerEmbedding]
  sid -->|no match| diar[Diarization]
  diar -->|no match| align[Alignment]
  align -->|no match| ocr[OCR]
  ocr -->|no match| lid[LanguageId]
  lid -->|no match| none["matched: false"]
```

KWS runs **before** STT because keyword packs are online transducers with `keywords.txt` and would otherwise be claimed as ASR. Audio tagging also runs before STT so dedicated CED / Zipformer AT packs (plus labels CSV) are not claimed as zipformer ASR, and before the generic enhancement and speaker heuristics.

TTS runs first, so a VITS-shaped folder (one model `.onnx` plus `tokens.txt`, which single-file ASR packs such as SenseVoice, NeMo CTC and Paraformer also have) needs a TTS signal to count as VITS. Order of the checks:

1. An `espeak-ng-data` folder, or `vits` in the folder name: VITS (cheap checks, the model file is not opened).
2. The ONNX `model_type` metadata: `vits` or `melo-vits` is VITS; any other value (for example `zipformer2`) rules VITS out.
3. No `model_type`: a `tokens.txt` that looks like an ASR vocabulary (`<blk>`, `<sos/eos>`, `<unk>`, the Whisper token `IQ==`) is not VITS, also when a lexicon is next to it (streaming ASR packs ship an HLG lexicon), and detection continues with the later domains. Other token files, such as melo, ARPAbet or pinyin symbol tables, keep the VITS claim.

A single `model.onnx` (or the only `.onnx`) is not claimed by the generic enhancement, speaker-embedding or alignment fallbacks without a signal: ONNX `model_type` `gtcrn` / `dpdfnet` for enhancement, metadata `framework` (`wespeaker`, `3d-speaker`, `nemo`) for speaker embedding, a `wav2vec2` name or a `vocab.json` for alignment. A name hint in the folder or file name still counts, and so does an explicit `modelType`.

Name hints use the model folder name and the file names only, never parent folders: a pack inside `vad-cache/` or `nemo-models/` is not a VAD or NeMo model because of where it lives. Hardware-specific builds (RK35xx, Ascend/CANN) are recognised from whole words of the folder name and file names (split at every character that is not a letter or digit, so `rknn` matches `model.rknn` but not a longer word that contains it) and from the `.rknn` / `.om` file extensions.

A domain counts as a hit when native detection succeeds and `modelType !== 'unknown'`. No match → `{ matched: false }` (no thrown error).

When you **know** the target feature, use that feature's `detect*Model` — avoids misclassification and returns full validation payload.

---

## QNN and ModelCategory

QNN release packs are **STT** models with a specific naming convention. A pack is built for one SoC and runs with the provider `qnn` (see [Running a QNN pack](execution-providers.md#running-a-qnn-pack)). Unified detect sets:

- `category: ModelCategory.Stt`
- `supportsQnn: true` when the asset name matches the QNN binary pattern (`isQnnModelName`). This is a catalog hint from the name, nothing more
- `qnn` when the folder holds QNN context binaries: what the files say about the pack (see [QNN facts from the files](#qnn-facts-from-the-files))

| Filter | Matches when |
| --- | --- |
| `ModelCategory.Qnn` | `category === Stt` && `supportsQnn === true` |
| `ModelCategory.Stt` | `category === Stt` && `supportsQnn !== true` |
| Other categories | `result.category === category` |

Use `detectModelResultMatchesCategory(ModelCategory.Qnn, result)` for QNN catalog slices.

### QNN facts from the files

For a folder (not a name), detect returns `qnn` when it holds QNN context binaries. What it says comes from the files and from the QNN runtime, never from names:

```ts
type QnnPackInfo = {
  contextBinaries: string[]; // model.bin, or encoder/predictor/decoder/joiner .bin, in that order
  socModel?: string;         // 'SM8650'
  socModelId?: number;       // the raw Qnn_SocModel_t id
  htpArch?: QnnHtpArch;      // 'V75', from the SDK's native SoC table
  binaryInfo: string;        // 'ok', or why there is no SoC
  inputWindowSec?: number;   // from info.txt num_seconds
  inputFrames?: number;      // from info.txt num_frames
  streaming?: boolean;       // info.txt states a chunk size: a streaming pack
  chunkMs?: number;          // from info.txt chunk_size=160ms / chunk_size_ms=160ms
};
```

| Field | Where it comes from |
| --- | --- |
| `contextBinaries` | the pack structure, which needs no runtime: `.bin` files with the role names the export workflows use (`model.bin`, `encoder.bin`, `predictor.bin`, `decoder.bin`, `joiner.bin`), or any `.bin` next to an `info.txt`. The folder itself, or the one folder directly below it. A path with a comma is left out (the paths cross the bridge comma-joined) |
| `socModel`, `socModelId` | the QNN System API only: `libQnnSystem.so` (the CPU-only part of the QNN runtime your app ships) maps each binary (a private mapping, the file is never modified) and `QnnSystemContext_getBinaryInfo` reports its `socModel` (binary info version 3), an id of `Qnn_SocModel_t`; the SDK maps the id to a name. The bytes of the file are never interpreted. Without the library (none shipped, iOS) there is no SoC and `binaryInfo` says `library_missing`. Other values: `symbol_missing`, `no_provider`, `unreadable_file`, `info_failed`, `soc_not_in_binary_info` (an older binary info version has no SoC id), `mixed_soc` (the binaries of one pack disagree). An id with no name in the SDK's table keeps `socModelId` and has no `socModel` |
| `htpArch` | the HTP generation of `socModel` in the SDK's one SoC table (native; the same table names the device's SoC) |
| `inputWindowSec`, `inputFrames` | `info.txt` in the pack folder (read up to 64 KiB): `num_seconds=5s` or `num_frames=100`. Frames are not converted to seconds. A pack without `info.txt` reports no window. The tensor shapes in the binary info are not used: the window cannot be derived from them without knowing the model's feature front end |
| `streaming`, `chunkMs` | `info.txt` of a streaming pack (`chunk_size=32`, `chunk_size=160ms` or `chunk_size_ms=160ms`): the result's `isStreaming` is then true for a transducer, and `chunkMs` is set when the size is in milliseconds |

`qnnPackMatchesDevice(pack, device)` compares `pack.socModel` with `getQnnDeviceInfo().soc`: `true` when equal, `false` when they differ or the device cannot run QNN, `null` when the pack names no SoC or the device SoC cannot be read. The SDK does not filter or switch models for you.

The model type comes from the role files first: `encoder.bin` + `predictor.bin` + `decoder.bin` is a paraformer, `encoder.bin` + `decoder.bin` + `joiner.bin` a transducer (NeMo by the usual name hints), `encoder.bin` + `decoder.bin` alone Moonshine when `info.txt` states `num_seconds` and Whisper when the pack has no `info.txt` (what the upstream export workflows write; both name their graphs `encoder` and `decoder`). A two-graph pack with any other `info.txt` gets no model type and an error that asks for `modelType` (its `qnn` facts are still returned). A single `model.bin` is one of the CTC-like kinds, told apart by the usual name hints as for ONNX models. The result's `paths` then holds the context binaries in the QNN keys (`qnnModel`, `qnnEncoder`, `qnnPredictor`, `qnnDecoder`, `qnnJoiner`) and `tokens`, never in the ONNX keys: the same keys a [custom init](stt-offline.md) takes, so both end in the same engine configuration. No ONNX check runs on a QNN pack.

Reading the SoC loads `libQnnSystem.so` into the process (kept loaded); detect of a QNN pack on a device without it still answers, with `binaryInfo: 'library_missing'`.

---

## API reference

### `detectModel(input, options?)`

```typescript
function detectModel(
  input: DetectModelInput,
  options?: DetectModelOptions
): Promise<DetectModelResult>;
```

```typescript
const r = await detectModel({ kind: 'fs', path: '/path/to/model' });
if (r.matched) console.log(r.category, r.modelType);
```

Single unified detect call after input resolution. On folder scans, matched results may include `paths`, `detectionSources`, and `detectedModels` when native file-based detection resolves them. `paths` holds only the non-empty entries and is left out when a detect resolves none, the same on Android and iOS, for the unified and every per-feature detect. The path keys of each feature live in one list per category, `src/detect/detectPathKeys.ts`, which a jest guard keeps equal to the native `PATH_TABLE` rows (`sherpa-onnx-model-path-fill.cpp`); every per-feature detect picks its `paths` through `pickDetectPaths` (trimmed values, keys outside the category's list are dropped). The unified detect keeps every non-empty key of the native map.

---

### `detectModelsBatch(inputs, options?)`

```typescript
function detectModelsBatch(
  inputs: readonly DetectModelInput[],
  options?: { concurrency?: number; includePaths?: boolean }
): Promise<DetectModelResult[]>;
```

```typescript
const rows = await detectModelsBatch([{ assetName: 'foo' }, { assetName: 'bar' }], { concurrency: 4 });
const withPaths = await detectModelsBatch(inputs, { includePaths: true });
```

Default concurrency: `8`. `includePaths` defaults to `false` (omit `paths` from matched batch rows). Single `detectModel` always includes `paths` when present. One native batch call per chunk. Result order matches input order.

---

### `detectModelResultMatchesCategory(category, result)`

```typescript
function detectModelResultMatchesCategory(
  category: ModelCategory,
  result: DetectModelMatchedResult
): boolean;
```

Call only when `result.matched === true`. Handles QNN / STT split — see [QNN](#qnn-and-modelcategory).

---

### `isQnnModelName(name)`

```typescript
function isQnnModelName(name: string): boolean;
```

Shared naming check for QNN context-binary releases (`sherpa-onnx-qnn-<SoC>-binary-...`), whatever the window naming (`-<N>-seconds-`, `-<N>s`, or none). It lists the catalog category only; what a pack targets is read from its files.

---

### `resolveFileSource(source, mode)`

```typescript
resolveFileSource(source, 'detect'): Promise<{ modelDir: string; assetName: string | null }>;
resolveFileSource(source, 'dir' | 'file'): Promise<string>;
resolveFileSource(sources, 'files'): Promise<Record<string, string>>;
```

The one resolver of a `FileSource` (`kind: 'auto'` included): `'detect'` gives the native detect inputs, `'dir'` the model directory for engine init, `'file'` the path of one model file and `'files'` the same for every value of a map. Unified and feature detect, engine init and custom configs all use it.

Invalid paths reject with `FILEIO_*` before native detection runs.

---

### `getCustomModelPathRequirements(category, modelType)`

```typescript
type CustomModelPathFieldKind = 'file' | 'dir';

type CustomModelPathField = {
  key: string;
  required: boolean;
  kind: CustomModelPathFieldKind;
};

type CustomModelPathRequirements = {
  fields: ReadonlyArray<CustomModelPathField>;
};

function getCustomModelPathRequirements(
  category: string,
  modelType: string
): Promise<CustomModelPathRequirements>;
```

Read-only schema for custom-init. Do not hardcode key lists in app code.

`fields` preserves declaration order from native C++ requirement tables. Each entry carries:

- `key` — config key passed to `customConfig` / `validateCustomModelPaths`
- `required` — whether native validation treats the key as mandatory
- `kind` — `'file'` or `'dir'`

Helpers (same module):

```typescript
function customModelPathFieldKeys(
  requirements: CustomModelPathRequirements
): string[];

function requiredCustomModelPathFieldKeys(
  requirements: CustomModelPathRequirements
): string[];
```

---

### `validateCustomModelPaths(category, modelType, paths)`

```typescript
function validateCustomModelPaths(
  category: string,
  modelType: string,
  paths: Record<string, string>
): Promise<{ ok: boolean; error?: string; missingRequired?: string[] }>;
```

Runtime validation on resolved absolute path strings. Used internally by `resolve*CustomConfigPaths` helpers.

---

### `DetectModelInput` / `DetectModelResult`

```typescript
type DetectModelInput = FileSource | { assetName: string; modelDir?: string };

type DetectModelResult =
  | { matched: false }
  | {
      matched: true;
      category: ModelCategory;
      modelType: string;
      languages: string[];
      quantization: Quantization;
      sizeTier: SizeTier;
      isStreaming: boolean;
      isHardwareSpecificUnsupported?: boolean;
      supportsQnn?: boolean;
      qnn?: QnnPackInfo;
      /** Non-empty resolved path keys from native folder detection. */
      paths?: Record<string, string>;
      detectionSources?: DetectionSource[];
      detectedModels?: DetectedModelEntry[];
    };
```

`paths` uses the same string keys as `validateCustomModelPaths` / custom init (`encoder`, `ttsModel`, `lexicon`, …). Only non-empty values are included. TTS `espeak-ng-data` is ignored and is not a path key.

Name-only input (`{ assetName }`) uses native name heuristics when no listable directory exists. For STT names:

- `isStreaming` is `true` only when the name says `streaming` or `online` (not `non-streaming`), or for LSTM transducers. No file check runs.
- The word `ctc` picks the CTC type of a family (`zipformer_ctc`, `nemo_ctc`).
- Hardware-specific names (RK35xx, Ascend, CANN) keep their type and set `isHardwareSpecificUnsupported`.
- Audio tagging claims a name only when it has an audio tagging token (`audio-tagging`, `ced`). `zipformer` alone is STT.

**Detected model rows.** Feature detect APIs retain entries with string `type` and `modelDir` fields. They discard malformed entries, and a malformed list is treated as empty.

**Language rows:** Native detect returns `languages` as `{ iso6391Hint, id }[]` on the raw bridge. Feature detect APIs expose the same shape on `detect*Model().languages`. Unified `detectModel()` still exposes `languages: string[]` (ISO hints only for download catalog). When folder/name heuristics produce no rows, native appends curated lists from [`catalog/model-language-catalog.json`](../catalog/model-language-catalog.json) and records `curatedCatalog` in `detectionSources`. Folder-derived rows always win when non-empty. See [model-languages.md](model-languages.md).

---

## Feature-specific detect APIs

Full payloads (`success`, `error`, `detectedModels`, `paths`, `detectionSources`) — use when initializing engines.

| Feature | Function | Guide |
| --- | --- | --- |
| STT offline | `detectSttModel` | [stt-offline.md — Detection](stt-offline.md#detectsttmodelsource-options) |
| STT streaming | `detectSttModel` | [stt-streaming.md](stt-streaming.md#detectsttmodelsource-options) |
| Keyword spotting | `detectKwsModel` | [kws-streaming.md](kws-streaming.md) |
| Audio tagging | `detectAudioTaggingModel` | [audio-tagging-offline.md](audio-tagging-offline.md) |
| TTS | `detectTtsModel` | [tts-offline.md — Model detection](tts-offline.md#detectttsmodelsource-options) |
| VAD | `detectVadModel` | [vad-streaming.md — Model detection](vad-streaming.md#detectvadmodelsource-options) |
| Punctuation | `detectPunctuationModel` | [punctuation-offline.md](punctuation-offline.md#detectpunctuationmodelsource-options) |
| Enhancement | `detectEnhancementModel` | [enhancement-offline.md](enhancement-offline.md#detectenhancementmodelsource-options) |
| Separation | `detectSeparationModel` | [separation-offline.md](separation-offline.md#detectseparationmodelsource-options) |
| Speaker identification | `detectSpeakerEmbeddingModel` | [speaker-identification-offline.md](speaker-identification-offline.md#detectspeakerembeddingmodelsource-options) |
| Alignment | `detectAlignmentModel` | [alignment-offline.md](alignment-offline.md#detectalignmentmodelsource-options) |

The download module uses unified batch detection internally. App catalog code should prefer `detect` over calling multiple `detect*Model` APIs in sequence.

---

## Types

- `FileSourceResolveMode` — The `detect`, `dir`, `file`, or `files` mode of `resolveFileSource`.
- `ResolvedDetectInput` — The model directory and optional asset name returned by `resolveFileSource` in detect mode.
- `DetectModelNameInput` — Name-only input to model detection.
- `DetectModelOptions` — Optional quantization preference for a single detection request.
- `DetectModelsBatchOptions` — Options for a batch model detection request.
- `CustomModelPathCategory`, `CustomModelPathValidationResult` — Supported custom-path schema categories and the returned validation result.
- `SttDetectPathKey`, `SttDetectPaths` — Field names and path map returned for STT.
- `TtsDetectPathKey`, `TtsDetectPaths` — Field names and path map returned for TTS.
- `VadDetectPathKey`, `VadDetectPaths` — Field names and path map returned for VAD.
- `EnhancementDetectPathKey`, `EnhancementDetectPaths` — Field names and path map returned for speech enhancement.
- `SeparationDetectPathKey`, `SeparationDetectPaths` — Field names and path map returned for source separation.
- `SpeakerEmbeddingDetectPathKey`, `SpeakerEmbeddingDetectPaths` — Field names and path map returned for speaker embeddings.
- `DiarizationDetectPathKey`, `DiarizationDetectPaths` — Field names and path map returned for speaker diarization.
- `PunctuationDetectPathKey`, `PunctuationDetectPaths` — Field names and path map returned for punctuation.
- `AlignmentDetectPathKey`, `AlignmentDetectPaths` — Field names and path map returned for alignment.
- `OcrDetectPathKey`, `OcrDetectPaths` — Field names and path map returned for OCR.
- `LanguageIdDetectPathKey`, `LanguageIdDetectPaths` — Field names and path map returned for language identification.
- `KwsDetectPathKey`, `KwsDetectPaths` — Field names and path map returned for keyword spotting.
- `AudioTaggingDetectPathKey`, `AudioTaggingDetectPaths` — Field names and path map returned for audio tagging.

## See also

- [Model setup](model-setup.md) — `FileSource`, bundled/PAD/downloaded paths
- [Model languages](model-languages.md) — language pickers
- [Ship model delivery (PAD & ODR)](model-delivery-pad-odr.md)
- [Memory & models](memory-and-models.md) — detect before heavy init
- [Execution providers](execution-providers.md) — running QNN packs, the pre-check reasons, the QNN runtime
- [File I/O](fileio.md) — `FileSource` type reference

## Error codes

- Import `AssetsErrorCode` as a type from `react-native-sherpa-onnx/utils` for the corresponding code strings.
- Import `DetectErrorCode` as a type from `react-native-sherpa-onnx/detect` for the corresponding code strings.

| Code | Meaning |
| --- | --- |
| `DETECT_FAILED` | `detectModel`: native model detection failed. |
| `DETECT_VALIDATE_FAILED` | Native custom model path validation failed. |
