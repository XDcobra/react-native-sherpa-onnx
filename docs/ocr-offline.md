# Offline OCR (`ocr`)

## Introduction

**Offline OCR** runs on decoded image frames held in an [`OfflineImageBuffer`](imagebuffer-offline.md) and writes plain text plus optional [`TextSpatialSpan`](textbuffer-offline.md) metadata into an empty [`OfflineTextBuffer`](textbuffer-offline.md).

Import path: **`react-native-sherpa-onnx/ocr`**. Families and packs: [Models](#models).

Recognize options and tasks are per family: [Recognize options by family](#recognize-options-by-family).

---

## Quick start

`image` is a **populated** offline image buffer; `textOut` is **empty** before the call (populate-once). Raw string ids that are not offline image/text buffers are rejected with **`OCR_*`** / buffer error codes.

### Single image → text + spatial spans

```ts
import {
  createOcr,
  detectOcrModel,
} from 'react-native-sherpa-onnx/ocr';
import {
  createOfflineImageBufferFromFiles,
  releasePipelineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import {
  createEmptyOfflineTextBuffer,
  getOfflineTextBufferTextSlice,
  getOfflineTextBufferSpatialSpansSlice,
  getPipelineTextBufferInfo,
  releasePipelineTextBuffer,
  type OfflineTextBufferInfo,
} from 'react-native-sherpa-onnx/textbuffer';

// Same pack directory for detect and init (FileSource).
// Optional: await ensureModel(ModelCategory.Ocr, 'ppocrv6-tiny') then use model.modelDir.
const modelDir = { kind: 'fs' as const, path: '/absolute/path/to/ppocrv6-tiny' };

// Step 1: pre-flight detect (native ValidateOcrPaths; check result.success)
const det = await detectOcrModel(modelDir, { modelType: 'auto' });
if (!det.success) {
  throw new Error(det.error ?? 'OCR detection failed');
}

// Step 2: create engine
const ocr = await createOcr({
  modelSource: modelDir,
  modelType: 'auto',
  provider: 'cpu',
  numThreads: 2,
});

// Step 3: allocate buffers (populated image in, empty text out)
const image = await createOfflineImageBufferFromFiles([
  { kind: 'fs', path: '/tmp/page.png' },
]);
const textOut = await createEmptyOfflineTextBuffer();

try {
  // Step 4: recognize (line spans; text is always filled)
  const page = await ocr.recognize(image, textOut, { granularity: 'line' });

  // Step 5: read text + optional spatial spans
  const info = (await getPipelineTextBufferInfo(
    textOut
  )) as OfflineTextBufferInfo;
  const text = await getOfflineTextBufferTextSlice(textOut, 0, info.utf16Length);
  const spans = info.hasSpatialSpans
    ? await getOfflineTextBufferSpatialSpansSlice(
        textOut,
        0,
        info.spatialSpanCount
      )
    : [];
  console.log(text, spans.length, page.spanCount);
  // if (page.modelType === 'doc_vlm' || page.modelType === 'nemotron_parse' || page.modelType === 'paddleocr_vl') {
  //   console.log(page.complete, page.stopReason, page.raw, page.content, page.elements, page.instruction);
  // }
} finally {
  // Step 6: release buffers + engine
  await releasePipelineImageBuffer(image);
  await releasePipelineTextBuffer(textOut);
  await ocr.destroy();
}
```

### Multi-frame + progress + cancel

```ts
const pages = await createOfflineImageBufferFromFiles([
  { kind: 'fs', path: '/tmp/page1.jpg' },
  { kind: 'fs', path: '/tmp/page2.jpg' },
  { kind: 'fs', path: '/tmp/page3.jpg' },
]);
const textOut = await createEmptyOfflineTextBuffer();
const ac = new AbortController();

try {
  const page = await ocr.recognize(pages, textOut, {
    frames: [0, 2], // subset of frame indices; default = all
    onProgress: ({ phase, done, total, frameIndex, frameCount }) =>
      console.log(phase, done, '/', total, 'frame', frameIndex, '/', frameCount),
    signal: ac.signal, // abort at phase / decode / box hooks → OCR_CANCELLED
  });
  console.log(page.modelType, page.spanCount);
} finally {
  await releasePipelineImageBuffer(pages);
  await releasePipelineTextBuffer(textOut);
}
```

---

## Buffer matrix

| Role | Type | Notes |
| --- | --- | --- |
| **Image in** | [`OfflineImageBuffer`](imagebuffer-offline.md) | Populated frames (`img_off_*`); decode once, reuse across recognizes |
| **Text out** | [`OfflineTextBuffer`](textbuffer-offline.md) | Empty before the call; filled once with plain text + spatial spans |
| **Engine** | `OcrEngine` via `createOcr` | `recognize` resolves `OcrRecognizeResult` (extras are not on the text buffer); `destroy`; readonly `instanceId` |

---

## Models

| `modelType` | Required files | Optional | When to use |
| --- | --- | --- | --- |
| `ppocr` | `det`, `rec`, `rec_dict` | `cls` | Phone default. Fast line OCR with overlay boxes on signs, receipts, and scans. Start with `ppocrv6-tiny`; step up to `ppocrv6-small` / `ppocrv6-medium` for accuracy. |
| `doctr` | `det`, `rec`, `manifest` | — | Same job as ppocr (detect + recognize + boxes) when the pack language set matches. `doctr-mobile` is the small `en`/`fr` pack; `doctr-default` is the larger Latin pack. |
| `doc_vlm` | `vision_encoder`, `vision_encoder_data`, `embed_tokens`, `embed_tokens_data`, `decoder`, `decoder_data`, `tokenizer`, `manifest` | — | Structured documents: page markdown, a table / formula / code block, or a pixel region. Needs more RAM. Most accurate: `docvlm-granite-258m-fp32`. `-q8` is the smallest working pack and about three times faster, but on some pages it repeats a line until `maxNewTokens`. The `-fp16` and `-q4f16` packs run the decoder in float16 and currently return no text on the CPU: the first token is already wrong. |
| `nemotron_parse` | granite octet plus `patch_embed`, `pos_embed` | `patch_embed_data` | Full-page markdown from a document photo. Larger VLM. Prefer `nemotron-3.5-parse-int8`. Alias `nemotron-parse` only (never bare `nemotron`). |
| `paddleocr_vl` | `vision_encoder`, `embedding`, `decoder`, `tokenizer` | `*_data`, `manifest` | One loaded session, pick a task per run (page, table, formula, chart, seal, spotting with boxes). Largest pack: `paddleocr-vl-1.6-fp16`. Alias `paddleocr-vl` only (never bare `paddleocr`). |
| `auto` | Resolves family from pack layout (manifest `family`, then layout heuristics) | — | When you do not want to hard-code `modelType`. Result extras follow the resolved family. |

Validate category: **`ocr`**. Detection: [model-detect.md](model-detect.md) · languages: [model-languages.md](model-languages.md) · downloads: [download-manager.md](download-manager.md) (`ModelCategory.Ocr`).

Use valid JSON for custom manifests and tokenizers. OCR reads escaped Unicode in manifest fields and resolves a tokenizer surrogate pair such as `\uD83D\uDE00` to one character, equivalent to literal UTF-8 in the same file.

---

## Recognize options by family

`engine.recognize(image, textOut, options?)` takes `OcrRecognizeOptionsOf<F>` for the loaded family. Omit `instruction` → `OCR_DEFAULT_INSTRUCTIONS[modelType]`.

Shared on every family (`OcrRecognizeOptionsBase`):

| Option | Effect |
| --- | --- |
| `frames` | Frame indices in the image buffer. Omit = all frames. |
| `crop` | `{ x, y, width, height }` in decoded-frame pixels. The engine crops first; span and element quads are translated back to the full frame. Omit = full frame. Outside the frame → `OCR_INVALID_REGION`. |
| `granularity` | Span level filter. Must be in `engine.capabilities.granularities` or `OCR_UNSUPPORTED_GRANULARITY`. |
| `readingDirection` | `'ltr'` (default) or `'rtl'`: the order of columns for families that detect text lines (`ppocr`, `doctr`, `paddleocr_vl` spotting). `'rtl'` also reads vertical text right to left (manga). VLM families keep the model's order. See [Text layout](#text-layout). |
| `onProgress` | Phase callbacks (`OCR_PROGRESS_PHASES`). |
| `progressMinIntervalMs` | Coalesce interval for progress events. Default `200`. `0` = unthrottled. |
| `signal` | Abort at the same hooks as progress → `OCR_CANCELLED`. |

### Text layout

What `recognize` writes into `textOut`:

- **Frames** are separated by a blank line (`\n\n`).
- **Line-detecting families** (`ppocr`, `doctr`, `paddleocr_vl` spotting) return their boxes in reading order: boxes on one text line are grouped into a line (`doctr` returns one box per word), columns are read one after the other (`readingDirection`), and lines become paragraphs from their geometry (gaps, first-line indents, lines that end early, a clearly larger title line). Lines of a paragraph are joined by a space (none between CJK characters; `exam-` + `ple` → `example`), paragraphs by a blank line. Every box keeps its span and quad, with its range in the new text.
- **VLM families** write the model's text in its own order; `doc_vlm`, `nemotron_parse` and `paddleocr_vl` keep paragraph breaks as blank lines.

The reader builds its blocks from this layout ([reader.md](reader.md#text-for-scans-and-comics)). The rules can change before 1.0.

### `ppocr`

```ts
type OcrRecognizeOptionsOf<'ppocr'> = {
  frames?: number[];
  granularity?: 'line';
  crop?: { x: number; y: number; width: number; height: number };
  onProgress?: (progress: OcrProgress) => void;
  progressMinIntervalMs?: number;
  signal?: AbortSignal;
};
```

| Option | Effect |
| --- | --- |
| `granularity` | `'line'` only. Line boxes land on `textOut` as spatial spans. |
| `crop` | Run detect/recognize on a pixel cutout. |
| *(no `instruction`)* | Line OCR. Init-time `ppocr` DB knobs (`detUnclipRatio` default `1.5`, `detBoxThresh` / `detBoxScoreThresh` default `0.3` / `0.5`) change box tightness; they are not recognize options. Omit a thresh to keep the family default; an explicit value is never remapped. |

### `doctr`

```ts
type OcrRecognizeOptionsOf<'doctr'> = {
  frames?: number[];
  granularity?: 'line';
  crop?: { x: number; y: number; width: number; height: number };
  onProgress?: (progress: OcrProgress) => void;
  progressMinIntervalMs?: number;
  signal?: AbortSignal;
};
```

| Option | Effect |
| --- | --- |
| `granularity` | `'line'` only. One span per detected word box, grouped into lines and paragraphs ([Text layout](#text-layout)). |
| `crop` | Run detect/recognize on a pixel cutout. |
| *(no `instruction`)* | Line OCR. Init-time `doctr` DB knobs match ppocr except thresh defaults `0.15` / `0.15`. |

### `doc_vlm`

```ts
type OcrRecognizeOptionsOf<'doc_vlm'> = {
  frames?: number[];
  granularity?: 'line' | 'block';
  crop?: { x: number; y: number; width: number; height: number };
  onProgress?: (progress: OcrProgress) => void;
  progressMinIntervalMs?: number;
  signal?: AbortSignal;
  instruction?:
    | { task: 'page' }
    | { task: 'element'; element: 'table' | 'formula' | 'code' }
    | { task: 'regionText'; region: { x: number; y: number; width: number; height: number } }
    | { task: 'identifyElement'; region: { x: number; y: number; width: number; height: number } };
  raw?: 'accepted' | 'full';
};
```

| Option | Effect |
| --- | --- |
| `granularity` | `'line'` for titles/tables with locs; `'block'` for picture/chart media. |
| `crop` | Allowed with `page` and `element`. Rejected with `regionText` / `identifyElement` (`OCR_INSTRUCTION_UNSUPPORTED`). |
| `raw` | `'accepted'` (default): stop decode on the first DocTags / prompt-only reject so the SDK parser does not wait on a stream it will not use. `'full'`: keep generating through EOS / `maxNewTokens` so a custom parser can read the complete model answer on `result.raw`. |

PaddleOCR-VL and Nemotron Parse remove trailing decoder padding and end-of-sequence tokens
before producing text and `raw` for a parsed result. PaddleOCR-VL also removes
trailing beginning-of-sequence tokens (`<s>`).

| | `page` | `element: 'table'` |
| --- | --- | --- |
| Image | ![page fixture](./images/ocr/page_01.png) | ![table fixture](./images/ocr/table_01.png) |
| `instruction` | `{ task: 'page' }` (default) | `{ task: 'element', element: 'table' }` |
| Format | `markdown` | `markdown` |
| Output | Quarterly Operations Report, shift summary, … | `\| Item \| Qty \| Price \|` |

| | `element: 'formula'` | `element: 'code'` |
| --- | --- | --- |
| Image | ![formula fixture](./images/ocr/formula_01.png) | ![code fixture](./images/ocr/code_01.png) |
| `instruction` | `{ task: 'element', element: 'formula' }` | `{ task: 'element', element: 'code' }` |
| Format | `latex` | `code` |
| Output | `E = m c ^ { \wedge } 2` | `def add(a, b): …` |

| | `regionText` | `identifyElement` |
| --- | --- | --- |
| Image | ![page fixture](./images/ocr/page_01.png) | ![page fixture](./images/ocr/page_01.png) |
| `instruction` | `{ task: 'regionText', region }` | `{ task: 'identifyElement', region }` |
| Format | `plain` | `plain` |
| Output | text inside `region` | short label for what is in `region` |

### `nemotron_parse`

```ts
type OcrRecognizeOptionsOf<'nemotron_parse'> = {
  frames?: number[];
  granularity?: 'line';
  crop?: { x: number; y: number; width: number; height: number };
  onProgress?: (progress: OcrProgress) => void;
  progressMinIntervalMs?: number;
  signal?: AbortSignal;
  instruction?: {
    task: 'page';
    output: { text: 'markdown'; layout: 'none'; textInPictures: true };
  };
};
```

| Option | Effect |
| --- | --- |
| `granularity` | `'line'` only. |
| `crop` | Run the page parse on a pixel cutout. |

| | `page` |
| --- | --- |
| Image | ![page fixture](./images/ocr/page_01.png) |
| `instruction` | `{ task: 'page', output: { text: 'markdown', layout: 'none', textInPictures: true } }` (default) |
| Format | `markdown` |
| Output | Quarterly Operations Report, shift summary, … |

### `paddleocr_vl`

Use **`provider: 'cpu'`** for `paddleocr-vl-1.6-fp16` (`createOcr` rejects `xnnpack`).

```ts
type OcrRecognizeOptionsOf<'paddleocr_vl'> = {
  frames?: number[];
  granularity?: 'line';
  crop?: { x: number; y: number; width: number; height: number };
  onProgress?: (progress: OcrProgress) => void;
  progressMinIntervalMs?: number;
  signal?: AbortSignal;
  instruction?: {
    task: 'ocr' | 'table' | 'formula' | 'chart' | 'seal' | 'spotting';
  };
};
```

| Option | Effect |
| --- | --- |
| `granularity` | `'line'` only. |
| `crop` | Run the chosen task on a pixel cutout. |

Init-only (not recognize): `maxNewTokens`, `paddleocrVl.maxPixels` (area cap; omit/`0` → task default).

| | `ocr` | `table` | `formula` |
| --- | --- | --- | --- |
| Image | ![page fixture](./images/ocr/page_01.png) | ![table fixture](./images/ocr/table_01.png) | ![formula fixture](./images/ocr/formula_01.png) |
| `instruction` | `{ task: 'ocr' }` (default) | `{ task: 'table' }` | `{ task: 'formula' }` |
| Format | `markdown` | `markdown` | `latex` |
| Output | Quarterly Operations Report, … | `\| Item \| Qty \| Price \|` | `E = m c^{2}` |

| | `chart` | `seal` | `spotting` |
| --- | --- | --- | --- |
| Image | ![chart fixture](./images/ocr/chart_01.png) | ![seal fixture](./images/ocr/seal_01.png) | ![spotting fixture](./images/ocr/spotting_01.png) |
| `instruction` | `{ task: 'chart' }` | `{ task: 'seal' }` | `{ task: 'spotting' }` |
| Format | `markdown` | `plain` | `plain` |
| Output | `\| Month \| Units \|` | `CITY HALL` / `SEAL 01` | `Hello World`, `Dock 12`, `Gate B` + line spans |

---

## API reference

Signatures from **`react-native-sherpa-onnx/ocr`**.

### `detectOcrModel(source, options?)`

File-based detection without initializing the engine. Unified detection: [model-detect.md](model-detect.md).

```ts
function detectOcrModel(
  source: FileSource,
  options?: { modelType?: OcrModelType; quantization?: QuantizationPreference }
): Promise<OcrDetectModelResult>;
```

```ts
const det = await detectOcrModel(
  { kind: 'fs', path: '/data/models/ppocrv6-tiny' },
  { modelType: 'auto' }
);
if (!det.success) throw new Error(det.error ?? 'OCR detection failed');
```

### `createOcr(options)`

```ts
function createOcr(options: OcrInitializeOptions): Promise<OcrEngine>;
```

```ts
const ocr = await createOcr({
  modelSource: { kind: 'fs', path: '/models/ppocrv6-tiny' },
  modelType: 'auto',
  quantization: 'auto',
  provider: 'cpu',
  numThreads: 2,
});
```

`provider` is a provider request: a string is one attempt, a list is tried in order, and nothing falls back to cpu on its own. When no attempt creates the engine, `createOcr` rejects with `OCR_PROVIDER_FAILED` (`error.userInfo.phase: 'init'`; the last attempt was not cpu), `OCR_INIT_FAILED` (the last attempt was cpu) or `OCR_OUT_OF_MEMORY`; `error.userInfo.attempts` lists the attempts of the first two. The engine's `executionProvider` and `providerAttempts` say which attempt created it. See [execution-providers.md](execution-providers.md#providerrequest). Init fields: [Types](#types).

All defaults and range rules are applied once in native code, identically on Android and iOS; an option you leave out takes its default:

| Option | Rule |
| --- | --- |
| `numThreads` | whole number, default 4 (below 1 = default) |
| `provider` | default `'cpu'` (blank = default) |
| `maxSideLen` | whole number, default 960 (below 1 = default) |
| `enableOrientationClassifier` | default true |
| `detBoxThresh` | number, default -1 (negative = the family default) |
| `detBoxScoreThresh` | number, default -1 (negative = the family default) |
| `detUnclipRatio` | number, default 1.5 |
| `maxNewTokens` | whole number >= 0, default 0 (0 = the family default, 8192) |
| `maxPixels` | whole number >= 0, default 0 (0 = the task default) |

An option value that is not usable rejects with `OCR_INVALID_ARGUMENT` naming the option, before any model file is read: a whole-number option that is not whole (`numThreads: 1.5`; it is never rounded), a number that is not finite, a negative `maxNewTokens` / `maxPixels`, or a value of the wrong type; so does a custom init with `customConfig` paths missing. The native init detects the model of `modelSource` itself (one call), and `quantization` is honoured on both platforms. A model that cannot be found, detected or loaded rejects with `OCR_INIT_FAILED`, `OCR_PROVIDER_FAILED` or `OCR_OUT_OF_MEMORY`.

Initializing an instance id that already exists (native module level) follows the shared [engine lifecycle](engine-lifecycle.md). Module codes: an id without a usable engine (a failed re-init included) rejects with `OCR_INSTANCE_NOT_FOUND`; a drain that does not end within 10 s rejects with `OCR_INSTANCE_BUSY`.

**Re-init and destroy while a recognize is going on (cancel rule).** A recognize has a cancel hook, so the quiesce step of a re-init or a destroy cancels every recognize of the id ([cancel table](engine-lifecycle.md#cancel-at-the-quiesce-step)): a running one rejects with `OCR_CANCELLED` at its next checkpoint and one that still waits behind it in the queue of the instance rejects at once (it does not wait for the runs ahead of it). The cancelled recognizes are not restored when the re-init then answers `OCR_INSTANCE_BUSY`. A destroy is never busy.

### `engine.recognize(imageBuffer, textOut, options?)`

Reads a populated image buffer; writes text (+ spatial spans) into an empty text buffer. Resolves `OcrRecognizeResult` (discriminated on `modelType`). Per-family `options`: [Recognize options by family](#recognize-options-by-family).

```ts
recognize(
  imageBuffer: OfflineImageBufferIdSource,
  textOut: OfflineTextBufferIdSource,
  options?: OcrRecognizeOptions
): Promise<OcrRecognizeResult>;
```

```ts
const page = await ocr.recognize(image, textOut, {
  granularity: 'line',
  frames: [0],
  crop: { x: 0, y: 0, width: 200, height: 80 },
  onProgress: (p) => console.log(p.phase, p.done, p.total),
  signal: ac.signal,
});
if (ocr.modelType === 'paddleocr_vl') {
  await ocr.recognize(image, textOut2, {
    instruction: { task: 'spotting' },
  });
} else if (ocr.modelType === 'doc_vlm') {
  await ocr.recognize(image, textOut2, {
    instruction: { task: 'element', element: 'table' },
  });
}
```

A recognize holds the engine for its whole run, and the abort signal is registered natively when the call starts, on both platforms: an abort that arrives while the run is still queued behind another run of the engine cancels it, and a cancel that was sent before the call started belongs to an older operation of that id and is dropped (so a late cancel never stops a later run that reuses an operation id).

### `engine.destroy()`

```ts
await ocr.destroy();
```

Frees the engine. The destroy resolves at once and is never `OCR_INSTANCE_BUSY`: a recognize that is still running is cancelled (it rejects with `OCR_CANCELLED`) and the engine is released when it has ended. Concurrent calls share one native call. On both platforms, `destroy()` rejects with `OCR_OUT_OF_MEMORY` if it runs out of memory or `OCR_DESTROY_FAILED` for other unexpected release failures. Calling it again retries the release. Other calls after it reject with `OCR_DESTROYED`.

### `engine.instanceId`

```ts
console.log(ocr.instanceId);
```

---

## Pipeline composition

### Typical upstream

| Source / feature | Buffer or handle | Notes |
| --- | --- | --- |
| App image files / URIs | `OfflineImageBuffer` (`img_off_*`) | `createOfflineImageBufferFromFiles` — PNG/JPEG; WebP when libwebp is opted in; HEIC via platform decoder |
| Reused page buffer | `OfflineImageBuffer` | Decode once; run OCR on `frames` subsets |

### Typical downstream

| Destination / feature | Buffer or handle | Notes |
| --- | --- | --- |
| Plain transcript | `OfflineTextBuffer` (`txt_off_*`) | `getOfflineTextBufferTextSlice` |
| Box overlay / layout UI | Spatial spans on same text buffer | Draws spans; does not parse markup. `getOfflineTextBufferSpatialSpansSlice` (`origin: 'ocr'`). Ready-made: [`OfflineImageBufferAnnotatedView`](imagebuffer-offline.md#offlineimagebufferannotatedview); own UI: [`mapTextSpatialSpansToFrame`](imagebuffer-offline.md#maptextspatialspanstoframespans-options) |
| Offline TTS | `OfflineTextBuffer` | Read aloud recognized text |
| Offline punctuation | `OfflineTextBuffer` | Optional cleanup before TTS |

```mermaid
flowchart LR
  A[OfflineImageBuffer] --> B["createOcr().recognize"]
  B --> C[OfflineTextBuffer text + spans]
  C --> D[UI overlay or TTS]
```

More end-to-end patterns: [feature-pipelines.md#ocr-offline-patterns](feature-pipelines.md#ocr-offline-patterns).

---

## JS Events

| Callback | Payload | Fires when | Notes |
| --- | --- | --- | --- |
| `onProgress` | `{ phase, done, total, frameIndex, frameCount }` | Before/after each backend phase; decode tokens; rec boxes | Native event `SherpaOnnxOcrProgress` filtered by `operationId`. Coalesced at `progressMinIntervalMs` (default 200, same as download). Phase / frame changes and `done === total` always emit. `0` = unthrottled. `total === 0` is indeterminate (no percent). `AbortSignal` is observed at the same hooks (not mid-`Ort::Run`). |

Known `phase` values (`OCR_PROGRESS_PHASES`): `preprocess`, `patch` (nemotron only), `vision`, `embed`, `prefill`, `decode` (VLM), `detect` / `recognize` (ppocr/doctr boxes), `parse` (VLM). Families may emit extra strings; do not switch on an exhaustive enum.

```ts
const page = await ocr.recognize(image, textOut, {
  onProgress: (p) => {
    if (p.total > 0) console.log(p.phase, `${p.done}/${p.total}`);
    else console.log(p.phase, '…');
  },
});
```

---

### `assertOcrCustomConfig(customConfig)`

```ts
function assertOcrCustomConfig(customConfig: Record<string, unknown>): void;
```

```ts
import { assertOcrCustomConfig } from 'react-native-sherpa-onnx/ocr';
assertOcrCustomConfig(customConfig);
```

Use in a custom model form before calling the engine factory. Throws `OCR_INVALID_ARGUMENT` if a supplied field is missing the basic `FileSource` shape: an object with a string `kind`. Use `validateCustomModelPaths` from [Model detection](model-detect.md) to check required fields against paths you have already resolved.

### PaddleOCR-VL pixel limits

```ts
const PADDLEOCR_VL_MIN_PIXELS: 112896;
const PADDLEOCR_VL_MOBILE_MAX_PIXELS: 401408;
const PADDLEOCR_VL_OFFICIAL_MAX_PIXELS: 1003520;
const PADDLEOCR_VL_SPOTTING_MAX_PIXELS: 1605632;
```

```ts
import { PADDLEOCR_VL_MOBILE_MAX_PIXELS } from 'react-native-sherpa-onnx/ocr';
const paddleocrVl = { maxPixels: PADDLEOCR_VL_MOBILE_MAX_PIXELS };
```

Use these constants for resize settings in a model picker. `PADDLEOCR_VL_MIN_PIXELS` is the resize floor. The mobile cap budgets 512 visual tokens. The official and spotting caps are the default ceilings for the other tasks and for spotting, respectively.

## Types

### Core OCR types (`react-native-sherpa-onnx/ocr`)

| Type | Description |
| --- | --- |
| `OcrModelType` | `'auto' \| 'ppocr' \| 'doctr' \| 'doc_vlm' \| 'nemotron_parse' \| 'paddleocr_vl'` |
| `OcrConcreteModelType` | Exclude `auto` |
| `OcrConcreteModelType` | Concrete backend family after load |
| `TextSpatialSpanLevel` | `'line' \| 'word' \| 'block'` |
| `OcrInitializeOptions` | Discriminated on `modelType`; shared `provider?`, `numThreads?`; VLM-only `maxNewTokens?` (`0` / omit → 8192) |
| `OcrPaddleocrVlTask` | `'ocr' \| 'table' \| 'formula' \| 'chart' \| 'seal' \| 'spotting'` |
| `OcrInstructionOf<F>` / `OcrTaskOf<F>` | Family-discriminated recognize instruction. Omit → `OCR_DEFAULT_INSTRUCTIONS[modelType]` |
| `OcrDbDetectorOptions` | Shared `detBoxThresh?` / `detBoxScoreThresh?` / `detUnclipRatio?` for ppocr and doctr (the `doctr` bag) |
| `OcrPpocrOptions` / `OcrVlmOptions` / `OcrPaddleocrVlOptions` | Family init bags (`paddleocrVl.maxPixels` is a cap; task is recognize-time only) |
| `OcrRecognizeOptionsOf<F>` | `frames?`, `granularity?`, `crop?`, `onProgress?`, `progressMinIntervalMs?` (default 200), `signal?`, plus `instruction?` and `raw?` (`'accepted'` \| `'full'`) on instruction families |
| `OcrRecognizeResult` | Discriminated on `modelType`. VLM families share `raw`/`content`/`elements`/`instruction`/`complete`/`stopReason`. `raw` is the decoded model stream even when our parsers fail (`content`/`elements` then empty). No public `markdown` / `doctags`. `complete` is `true` only on a natural stop (not `maxNewTokens`). The native payload is shaped once in shared C++ and converted generically on both platforms, so the keys are identical; it carries no spans (they stay in the text buffer) |
| `OcrContent` | `{ format: 'markdown' \| 'plain' \| 'latex' \| 'code', value }` (`code` also has `language`) |
| `OcrElement` | `{ kind, frameIndex, quad, utf16Start, utf16End, headingLevel, checked }` |
| `OCR_CAPABILITIES` | Per-family `tasks`, `granularities`, `supportsCrop`, `producesElements` |
| `OcrVlmStopReason` | `'doctag_end' \| 'eos' \| 'max_new_tokens' \| 'invalid_sequence'`. `invalid_sequence` = Granite stream left the DocTags grammar. Default `raw: 'accepted'` stops decode there; `raw: 'full'` continues so `result.raw` is the complete stream |
| `OcrProgress` | `{ phase, done, total, frameIndex, frameCount }`. `total === 0` → indeterminate |
| `OCR_PROGRESS_PHASES` | Known phase names; extra strings are allowed |
| `OcrDetectModelResult` | `detectOcrModel` return |
| `OcrEngine` | `recognize` / `destroy` / `instanceId` |
| `OcrErrorCode` | Error code constants |

### Related buffer types

| Type | Description |
| --- | --- |
| `OfflineImageBufferIdSource` | Image ref or handle passed to `recognize` |
| `OfflineTextBufferIdSource` | Empty text out ref or handle |
| `TextSpatialSpan` | Span with `origin: 'ocr'`, boxes, frame index |

See [imagebuffer-offline.md](imagebuffer-offline.md) and [textbuffer-offline.md](textbuffer-offline.md).

### Additional exported types

- `OcrPixelRect`, `OcrQuad` — A rectangular crop and a four-corner output region in image coordinates.
- `OcrInstructionModelType` — OCR families that accept recognize-time instructions.
- `OcrDocVlmInstruction`, `OcrNemotronParseInstruction`, `OcrPaddleocrVlInstruction` — Instructions accepted by each of the three VLM families.
- `OcrDocVlmElement`, `OcrElementKind` — A DocVLM output element and the discriminator for an OCR element.
- `OcrVlmRawMode`, `OcrStopReasonOf` — Raw stream mode and the set of stop reasons for a given VLM family.
- `OcrCapabilitiesOf`, `OcrEngineOf`, `OcrRecognizeResultOf` — The capabilities, engine shape, and recognition result for a given OCR family.
- `OcrEngineForInit` — Infers the engine type returned from a set of initialization options.
- `OcrProgressPhase` — Phase of an OCR progress event.
- `OcrInitializeOptionsAuto`, `OcrInitializeOptionsPpocr`, `OcrInitializeOptionsDoctr`, `OcrInitializeOptionsDocVlm`, `OcrInitializeOptionsNemotronParse`, `OcrInitializeOptionsPaddleocrVl` — Auto-detect and per-family initialization variants.
- `OcrCustomInitializeOptions`, `OcrCustomConfig`, `OcrCustomConfigByModelType`, `OcrCustomPathKey` — Explicit-file init options, file layout, per-family mapping, and available file field names.
- `OcrPpocrCustomConfig`, `OcrDoctrCustomConfig`, `OcrDocVlmCustomConfig` — Explicit file layouts for PP-OCR, DocTR, and DocVLM.

---

## Error codes

| Error code | Explanation |
| --- | --- |
| `OCR_DETECT_FAILED` | `detectOcrModel` failed (native validation / layout). |
| `OCR_DESTROYED` | A call on an engine after `destroy()`. |
| `OCR_INSTANCE_NOT_FOUND` | The id has no usable engine: never initialized, destroyed natively, or its re-init failed. A method of an engine object after its own `destroy()` throws `OCR_DESTROYED` in JS instead (no native call). |
| `OCR_INSTANCE_BUSY` | `createOcr` on an id whose init is already running, or whose engine is still used by a recognize that did not end in time. A destroy is never busy. |
| `OCR_INVALID_ARGUMENT` | Bad options (e.g. invalid frame index, a non-integer / negative `maxNewTokens` or `paddleocrVl.maxPixels`). |
| `OCR_INSTRUCTION_MODEL_TYPE_MISMATCH` | Recognize spec `modelType` does not match the loaded engine. |
| `OCR_INSTRUCTION_UNSUPPORTED` | Task / combination not in `capabilities.tasks` (or crop + Granite region). |
| `OCR_INVALID_REGION` | Region is empty or outside the (cropped) frame. |
| `OCR_UNSUPPORTED_GRANULARITY` | Requested span level is not in `capabilities.granularities`. |
| `OCR_INVALID_RECOGNIZE_SPEC` | Spec string failed to parse. |
| `OCR_PARSE_UNKNOWN_KIND` | Markup emitted an unmapped element kind; `recognize` keeps `raw` and leaves `content`/`elements` empty. |
| `OCR_CAPABILITIES_MISMATCH` | Native reported a task TypeScript does not know (init). |
| `OCR_IMAGE_BUFFER_NOT_FOUND` | Image buffer id missing from registry. |
| `OCR_IMAGE_BUFFER_EMPTY` | Image buffer has no frames. |
| `OCR_FRAME_READ_FAILED` | Could not read a requested frame. |
| `OCR_RECOGNIZE_FAILED` | Native recognize / backend failure. |
| `OCR_ALREADY_POPULATED` | `textOut` was already populated; output must be **empty**. |
| `OCR_CANCELLED` | `AbortSignal` aborted at a progress hook (phase / decode step / rec box); `name` is `'AbortError'`. |
| `OCR_INTERNAL_ERROR` | Unexpected native failure, also a malformed native recognize result. |
| `OCR_INIT_FAILED` | `createOcr`: no attempt created the engine and the last attempt was cpu (a model problem, e.g. missing contrib ops such as `GroupQueryAttention`), or the call failed before the first attempt. `error.userInfo.attempts` lists the attempts made (empty before the first one). |
| `OCR_PROVIDER_FAILED` | `createOcr`: every attempt failed and the last one was not cpu (`error.userInfo.phase: 'init'`, `provider` is that last attempt, `attempts` lists all; e.g. `paddleocr-vl-1.6-fp16` + `xnnpack`). A run: the engine runs on a provider other than cpu and the run failed (`phase: 'run'`; re-create the engine with `provider: 'cpu'`). See [execution-providers.md](execution-providers.md#errors-module_provider_failed). |
| `OCR_OUT_OF_MEMORY` | `createOcr`: the process ran out of memory while loading the model. It ends the attempt list. |
| `PROVIDER_INVALID_REQUEST` | `createOcr`: the `provider` option is an empty string, an empty list or has an entry that is not a single-line string; rejected before any native call (see [execution-providers.md](execution-providers.md#providerrequest)) |
| `FILEIO_*` | File / URI resolution for **`FileSource`** before or during model init. |
| `OCR_DESTROY_FAILED` | The native release failed unexpectedly. On both platforms, a destroy that runs out of memory rejects with `OCR_OUT_OF_MEMORY`. |

---

## Use case examples

<details>
<summary>Download pack, detect, then OCR a page (ppocr)</summary>

```ts
import { ModelCategory, ensureModel } from 'react-native-sherpa-onnx/download';
import {
  createOcr,
  detectOcrModel,
} from 'react-native-sherpa-onnx/ocr';

const model = await ensureModel(ModelCategory.Ocr, 'ppocrv6-tiny');
const source = { kind: 'fs' as const, path: model.modelDir };
const det = await detectOcrModel(source);
if (!det.success) {
  throw new Error(det.error ?? 'bad OCR pack');
}
const ocr = await createOcr({ modelSource: source, modelType: 'ppocr' });
// … recognize as in Quick start …
await ocr.destroy();
```

</details>

<details>
<summary>Download pack, detect, then OCR a page (doctr)</summary>

```ts
import { ModelCategory, ensureModel } from 'react-native-sherpa-onnx/download';
import {
  createOcr,
  detectOcrModel,
} from 'react-native-sherpa-onnx/ocr';

const model = await ensureModel(ModelCategory.Ocr, 'doctr-mobile');
const source = { kind: 'fs' as const, path: model.modelDir };
const det = await detectOcrModel(source);
if (!det.success) {
  throw new Error(det.error ?? 'bad DocTR pack');
}
const ocr = await createOcr({ modelSource: source, modelType: 'doctr' });
// … recognize as in Quick start …
await ocr.destroy();
```

</details>

<details>
<summary>Download pack, detect, then read DocTags (doc_vlm)</summary>

```ts
import { ModelCategory, ensureModel } from 'react-native-sherpa-onnx/download';
import {
  createOcr,
  detectOcrModel,
} from 'react-native-sherpa-onnx/ocr';

const model = await ensureModel(ModelCategory.Ocr, 'docvlm-granite-258m-fp32');
const source = { kind: 'fs' as const, path: model.modelDir };
const det = await detectOcrModel(source);
if (!det.success) {
  throw new Error(det.error ?? 'bad doc_vlm pack');
}
const ocr = await createOcr({
  modelSource: source,
  modelType: 'doc_vlm',
  maxNewTokens: 512,
});
const page = await ocr.recognize(image, textOut, { granularity: 'line' });
if (page.modelType === 'doc_vlm') {
  console.log(page.complete, page.stopReason, page.raw, page.content, page.elements, page.instruction);
}
await ocr.destroy();
```

</details>

<details>
<summary>Local pack, detect, then read native markup (nemotron_parse)</summary>

```ts
import {
  createOcr,
  detectOcrModel,
} from 'react-native-sherpa-onnx/ocr';

const source = {
  kind: 'fs' as const,
  path: '/data/models/nemotron-3.5-parse-int8',
};
const det = await detectOcrModel(source, { modelType: 'nemotron_parse' });
if (!det.success) {
  throw new Error(det.error ?? 'bad nemotron_parse pack');
}
const ocr = await createOcr({
  modelSource: source,
  modelType: 'nemotron_parse',
  maxNewTokens: 512,
});
const page = await ocr.recognize(image, textOut, { granularity: 'line' });
if (page.modelType === 'nemotron_parse') {
  console.log(page.complete, page.stopReason, page.raw, page.content, page.elements, page.instruction);
}
await ocr.destroy();
```

</details>

<details>
<summary>Multi-page buffer, OCR selected frames only</summary>

```ts
const pages = await createOfflineImageBufferFromFiles([
  { kind: 'fs', path: '/tmp/p1.png' },
  { kind: 'fs', path: '/tmp/p2.png' },
]);
const textOut = await createEmptyOfflineTextBuffer();
const page = await ocr.recognize(pages, textOut, {
  frames: [1],
  granularity: 'line',
});
console.log(page.spanCount);
```

</details>

<details>
<summary>Read spatial spans for a box overlay</summary>

```tsx
import { OfflineImageBufferAnnotatedView } from 'react-native-sherpa-onnx/imagebuffer';

<OfflineImageBufferAnnotatedView
  buffer={image}
  text={textOut}
  frameIndex={0}
  onSpanPress={(e) => console.log(e.index, e.utf16Start, e.quad)}
/>
```

Or map yourself (`ocr` quads are already frame pixels; `textLayer` needs `mapTextSpatialSpansToFrame`):

```ts
const info = (await getPipelineTextBufferInfo(textOut)) as OfflineTextBufferInfo;
if (info.hasSpatialSpans) {
  const spans = await getOfflineTextBufferSpatialSpansSlice(
    textOut,
    0,
    info.spatialSpanCount
  );
  for (const s of spans) {
    console.log(s.origin, s.frameIndex, s.quad);
  }
}
```

</details>

<details>
<summary>Scan-only PDF (no text layer) → rasterize → recognize</summary>

```ts
import { createEmptyOfflineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';
import { releasePipelineImageBuffer } from 'react-native-sherpa-onnx/imagebuffer';
import {
  extractPdfTextLayer,
  PdfErrorCode,
  rasterizePdfPages,
} from 'react-native-sherpa-onnx/pdf';

const pdf = { kind: 'fs' as const, path: '/tmp/scan.pdf' };

// 1) Prefer digital text when present (app-owned switch; no SDK auto).
const probeOut = await createEmptyOfflineTextBuffer();
try {
  await extractPdfTextLayer(pdf, probeOut);
  // Digital PDF: text + spans already in probeOut — skip OCR.
} catch (err) {
  const msg = err instanceof Error ? err.message : String(err);
  if (!msg.includes(PdfErrorCode.NO_TEXT_LAYER)) throw err;

  // 2) No glyph layer → page bitmaps into OfflineImageBuffer.
  const pages = await rasterizePdfPages(pdf, {
    pages: 'all',
    dpi: 144,
    maxSide: 2048,
  });

  // 3) Same OCR path as a normal image buffer.
  const textOut = await createEmptyOfflineTextBuffer();
  const page = await ocr.recognize(pages, textOut, { granularity: 'line' });
  console.log(page.spanCount);

  await releasePipelineImageBuffer(pages);
}
```

Requires opt-in PDFium — see [pdf-offline.md](pdf-offline.md).

</details>

---

## Example app


| ![OCR offline 1](./images/example/ocr_offline_1.png) | ![OCR offline 2](./images/example/ocr_offline_2.png) | ![OCR offline 3](./images/example/ocr_offline_3.png) |
| --- | --- | --- |


The monorepo example exposes **Home → Vision → OCR** (`example/src/screens/ocr/OCRScreen.tsx`) as a developer showcase for this API. See [example/README.md](../example/README.md#ocr-offline).

---

## See also

- [PDF](pdf-offline.md) (text-layer extract + page raster → ImageBuffer; opt-in PDFium; OCR stays explicit)
- [E-documents](document-offline.md) (EPUB/FB2/MOBI markup → TextBuffer; CBZ/CBR / image-only spine → ImageBuffer; OCR stays explicit)
- [ImageBuffer offline](imagebuffer-offline.md) (typical **source** of frames)
- [TextBuffer offline](textbuffer-offline.md) (text + spatial spans)
- [Feature pipelines](feature-pipelines.md#ocr-offline-patterns)
- [Model setup](model-setup.md)
- [Model detection](model-detect.md)
- [Model languages](model-languages.md) (`getPpocrLanguages`, `getDoctrLanguages`, `DOC_VLM_ISO6391_HINTS`, `NEMOTRON_PARSE_ISO6391_HINTS`, `iso6391HintsForOcrModelType`)
- [Download manager](download-manager.md) (`ModelCategory.Ocr`)
- [Execution providers](execution-providers.md)
- [Native diagnostics](native-diagnostics.md)

---

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
