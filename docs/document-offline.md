# Offline e-documents (`react-native-sherpa-onnx/document`)

Two APIs, one buffer type per call:

1. **`extractDocumentText`** — markup → `OfflineTextBuffer` (`origin: 'markup'`). **Never OCR.**
2. **`extractDocumentImages`** — image-only sections / CBZ / CBR → `OfflineImageBuffer`.

`detectDocumentFormat` tells the container format by content before either call, e.g. to check a picked file whose name says `.txt`.

Source adapter like [`pdf/`](pdf-offline.md), not OCR. To display a book, build a reader document from these buffers with the [reader API](reader.md) (`loadReaderDocument`). Recognize stays `createOcr().recognize` on the ImageBuffer. The usual sink is TTS on whatever text the **app** concatenated; any feature that takes an `OfflineTextBuffer` can sit there instead.

libarchive is **default-on**. Disable at build time → `DOCUMENT_ARCHIVE_DISABLED` (no `isLibarchiveEnabled()`). Log tag `[SherpaOnnx:doc]`.

**lexbor is opt-in (default off).** EPUB/MOBI HTML text extract needs it. Enable with `sherpaOnnxEnableLexbor=true` (Android) or `SHERPA_ONNX_ENABLE_LEXBOR=1` (iOS); otherwise `extractDocumentText` for those formats returns `DOCUMENT_LEXBOR_DISABLED`. FB2 (pugixml) and CBZ/CBR image extract do not require lexbor.

## Typical pipeline

The SDK does not sniff-then-dispatch. Start with `extractDocumentText` unless you already know it is a comic. Every branch ends on an `OfflineTextBuffer` (markup, OCR, or app-joined). **Typical goal is TTS** (`createTts().synthesize`). Because buffers are the pipeline contract, any other feature that takes that TextBuffer works the same way — offline punctuation, alignment, and so on. See [feature-pipelines.md](feature-pipelines.md).

Example **Read aloud** follows the `document/` branch into TTS; scan-PDF raster lives on Vision → OCR.

```mermaid
flowchart TD
  F[FileSource]
  F -->|EPUB / FB2 / MOBI / CBZ / CBR| DT["extractDocumentText"]
  F -->|"PDF — pdf/ not document/"| PT["extractPdfTextLayer"]

  DT -->|"ok, imageOnly empty — hello.epub / hello.fb2 / hello.mobi / hello.azw3"| TTS1["TTS / any TextBuffer feature"]
  DT -->|"ok + imageOnly — mixed.epub / MOBI scan part"| DI1["extractDocumentImages"]
  DI1 --> OCR1["createOcr().recognize"]
  OCR1 --> JOIN["app: concat markup + OCR by sectionIndex"]
  DT -.-> JOIN
  JOIN --> TTS2["TTS / any TextBuffer feature"]
  DT -->|"DOCUMENT_NO_TEXT — manga.cbz / CBR"| DI2["extractDocumentImages"]
  DI2 --> OCR2["createOcr().recognize"]
  OCR2 --> TTS3["TTS / any TextBuffer feature"]

  PT -->|"ok — digital PDF"| TTS4["TTS / any TextBuffer feature"]
  PT -->|"PDF_NO_TEXT_LAYER — scan PDF"| RZ["rasterizePdfPages"]
  RZ --> OCR3["createOcr().recognize"]
  OCR3 --> TTS5["TTS / any TextBuffer feature"]
```

`extractDocumentImages` first is valid for a known CBZ/CBR. Pure-text books must not take that shortcut (`DOCUMENT_NO_IMAGES`).

## Quick start — text

```ts
import { createEmptyOfflineTextBuffer } from 'react-native-sherpa-onnx/textbuffer';
import { extractDocumentText } from 'react-native-sherpa-onnx/document';

// textOut must be empty (populate-once, same ownership as extractPdfTextLayer).
const textOut = await createEmptyOfflineTextBuffer();
const result = await extractDocumentText(
  { kind: 'fs', path: '/path/to/book.epub' },
  textOut
);
// result.buffer === textOut. origin on spans is 'markup'.
console.log(result.format, result.sectionCount, result.imageOnlySections.length);
// imageOnlySections.length > 0 → mixed book: also run extractDocumentImages (below).
// CBZ/CBR throw DOCUMENT_NO_TEXT here — catch and go to images, not a generic failure.
```

## Quick start — images

```tsx
import {
  getOfflineImageBufferFrameInfo,
  OfflineImageBufferFrameView,
  releasePipelineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import { extractDocumentImages } from 'react-native-sherpa-onnx/document';

// Returns a result, not a buffer: images.buffer is the OfflineImageBuffer handle.
const images = await extractDocumentImages(
  { kind: 'fs', path: '/path/to/book.cbz' },
  { maxSide: 2048 } // longest-edge cap; default 4096, <= 0 disables
);
// CBZ/CBR: one frame per decodable page (natural sort). EPUB: only image-only spine items.
const f0 = await getOfflineImageBufferFrameInfo(images.buffer, 0);
console.log(images.format, images.frameCount, f0.href, f0.pageNumber);

<OfflineImageBufferFrameView
  buffer={images.buffer}
  frameIndex={0}
  resizeMode="contain"
  style={{ width: '100%', height: 240 }}
/>

// Optional: await ocr.recognize(images.buffer, ocrOut); then TTS on OCR text.
await releasePipelineImageBuffer(images.buffer);
```

## Mixed books (app, not SDK)

A **mixed book** is an EPUB/FB2/MOBI whose spine has flowing markup **and** image-only items (scan chapters). Impact:

- `extractDocumentText` **succeeds**. The markup buffer contains only text chapters. Scan chapters are **absent** from that buffer — TTS on markup alone skips them.
- `imageOnlySections` is the gap list (`sectionIndex` + `href`). That is the signal to also extract images; it is not an error.
- `extractDocumentImages` returns **exactly those sections**, not every `<img>` in a text chapter (no cover harvest, no decorative art).
- OCR writes a **second** TextBuffer (`origin: 'ocr'`). The SDK does not merge, interleave, or speak. The app concatenates markup + OCR slices by `sectionIndex`, then TTS that string.
- There is no `interleaveDocumentText`. AnnotatedView draws `ocr` quads, not `markup` (null quads).

```ts
const markupOut = await createEmptyOfflineTextBuffer();
const text = await extractDocumentText(src, markupOut);

if (text.imageOnlySections.length === 0) {
  // Pure text: TTS markupOut. extractDocumentImages would be DOCUMENT_NO_IMAGES.
} else {
  // Mixed: markupOut is incomplete for read-aloud until OCR fills the gaps.
  const images = await extractDocumentImages(src);
  const ocrOut = await createEmptyOfflineTextBuffer();
  await ocr.recognize(images.buffer, ocrOut);
  // Join markup + OCR blocks by sectionIndex in the app, then createTts().synthesize(joined).
}
```

## API reference

From `react-native-sherpa-onnx/document`.

#### `extractDocumentText(source, textOut, options?)`

```ts
function extractDocumentText(
  source: FileSource,
  textOut: OfflineTextBufferIdSource,
  options?: ExtractDocumentTextOptions
): Promise<ExtractDocumentTextResult>;
```

`source` is a `FileSource` (see [fileio.md](fileio.md)). Options: `signal`, `onProgress`.

| Kind | How the file is opened |
| --- | --- |
| `fs` / `app` (`cache`, `files`, …) / `pad` / iOS `appBundle` / iOS `securityScoped` | Direct seekable path. |
| Android `app` + `apkAsset` | APK zip entry has no fd. Copied to `<cache>/fileio_apkasset/…` on first open; later opens are a cache hit. |
| Android `contentUri` with ParcelFileDescriptor | Opened via `/proc/self/fd/N` (seekable). |
| Android `contentUri` stream (no PFD) | `DOCUMENT_OPEN_FAILED` (not `fileio_nofd`). |

```ts
type ExtractDocumentTextResult = {
  buffer: OfflineTextBufferHandle; // === textOut
  format: 'epub' | 'fb2' | 'mobi';
  sectionCount: number;
  sections: DocumentSectionInfo[];
  imageOnlySections: DocumentSectionInfo[];
  spatialSpanCount: number;
  structure?: DocumentStructure; // EPUB, FB2, MOBI / AZW3
};

type DocumentSectionInfo = {
  sectionIndex: number; // 0-based reading order
  href?: string;
  kind: 'text' | 'image';
};
```

```ts
type DocumentStructure = {
  format: 'epub' | 'fb2' | 'mobi' | 'pdf'; // each format versions its rules
  version: number; // structure rules version of that format
  blockCount: number;
  sections: {
    sectionIndex: number;
    href: string;
    kind: 'text' | 'image' | 'page'; // 'page': PDF page
    title?: string; // TOC entry, else first heading
    titleSource: 'toc' | 'heading' | 'none';
    label?: string; // printed PDF page label
    utf16Start: number;
    utf16End: number;
    firstBlock: number;
    blockCount: number;
  }[];
  metadata: { title?: string; creator?: string; language?: string };
};
```

For EPUB, FB2 and MOBI / AZW3, the buffer also carries a **reading structure**: sections with TOC titles, and blocks (paragraph, heading, image, separator) with their text ranges. It stays in native memory next to the text; `structure` is its summary. The [reader API](reader.md) builds on it, and its decomposition rules (including whitespace handling) are described there, versioned per format. CBZ / CBR have no `structure`. PDFs get one from `extractPdfTextLayer(…, { layout: 'paragraphs' })` ([pdf-offline.md](pdf-offline.md#reading-text-and-structure)).

`sectionCount` / `sections` are linear spine items (`linear="yes"` or missing). `imageOnlySections` is a subset. Whole document without markup → `DOCUMENT_NO_TEXT`. Mixed EPUB is not an error.

Progress: `SherpaOnnxDocProgress` `{ done, total, phase }` (`open` / `section` / `entry` / `done`).

#### `extractDocumentImages(source, options?)`

```ts
function extractDocumentImages(
  source: FileSource,
  options?: ExtractDocumentImagesOptions
): Promise<ExtractDocumentImagesResult>;
```

```ts
type ExtractDocumentImagesResult = {
  buffer: OfflineImageBufferHandle;
  format: 'epub' | 'fb2' | 'mobi' | 'cbz' | 'cbr';
  frameCount: number;
};
```

| Option | Default | Notes |
|--------|---------|--------|
| `maxSide` | `4096` | longest-edge cap after decode; `<= 0` disables |
| `scope` | `'imageSections'` | `'all'` (EPUB): also the images inside text sections, one frame per unique image path, in reading order (frame `href` = archive path). Used by the reader for image blocks. |
| `strategy` | `'decode-all'` | `'lazy-lru'`: comic pages (CBZ / CBR) stay in the archive and are decoded when a frame is needed. Frame sizes are known up front (`expectedWidth` / `expectedHeight` in the frame info), and the file stays open until the buffer is released. Other formats decode as with `'decode-all'`. |
| `hotFrames` | `8` | `'lazy-lru'` only: decoded pages kept in memory, clamped **1..32** |
| `signal` / `onProgress` | — | cancel / progress |

| Input | Frames |
|-------|--------|
| CBZ / CBR | Image files, natural sort; skip `ComicInfo.xml` / thumbs / `.` files; skip undecodable codecs |
| EPUB / FB2 / MOBI image-only sections | Those sections only, order = `sectionIndex` |
| EPUB with `scope: 'all'` | Every image referenced in reading order (image-only sections and inline `img` / SVG `image`), each path once |
| Pure text document | `DOCUMENT_NO_IMAGES` |

Text extract first is optional. After a successful text extract with empty `imageOnlySections`, images still return `DOCUMENT_NO_IMAGES`. Zero decodable frames after skips → `DOCUMENT_NO_IMAGES`.

CBZ/CBR `pageNumber` is 1-based **after** sort; `href` is the archive path. EPUB/FB2 frames use `sectionIndex` + `href`. MOBI image frames use `href` like `recindex:1`.

#### `detectDocumentFormat(source)`

```ts
function detectDocumentFormat(
  source: FileSource
): Promise<'epub' | 'fb2' | 'mobi' | 'cbz' | 'cbr' | 'pdf' | null>;
```

Reads the file signature and, for ZIP / RAR, the archive entries. Nothing is extracted and lexbor is not needed. `null` for any other content (plain text, HTML, unknown). Also reports `'pdf'`, which this module does not extract (use [`pdf/`](pdf-offline.md)). Errors: `DOCUMENT_INVALID_ARGUMENT`, `DOCUMENT_OPEN_FAILED` (unreadable file or broken archive), `DOCUMENT_ARCHIVE_DISABLED` (ZIP / RAR without libarchive).

## Formats

Sniff is by file signature / container, not extension. `format` is on the result; [`detectDocumentFormat`](#detectdocumentformatsource) gives it without extracting. Capability only — dispatch is [Typical pipeline](#typical-pipeline).

| Format | `extractDocumentText` | `extractDocumentImages` |
|--------|----------------------|-------------------------|
| EPUB 2 / 3 | Spine XHTML, reading order; `linear="no"` skipped | Spine items **without** extractable text |
| FB2 / FB2.ZIP / FBZ | XML document order (`format: 'fb2'` even inside a zip) | Sections without accompanying text (`<binary>`) |
| CBZ | `DOCUMENT_NO_TEXT` | ZIP images, natural sort of archive paths |
| CBR | `DOCUMENT_NO_TEXT` | Same as CBZ; RAR/RAR5 via libarchive |
| MOBI / PRC / AZW / AZW3 (KF8), no DRM | PalmDOC / HUFF/CDIC HTML in reading order | Image-only parts (`recindex`), not cover art |

Successful text + empty `imageOnlySections` → later images call is `DOCUMENT_NO_IMAGES`. Successful text + `imageOnlySections.length > 0` is a **mixed book**, not an error. Whole-document no markup (CBZ/CBR, scan EPUB) → `DOCUMENT_NO_TEXT`; images still work (undecodable files skipped).

Out of scope: PDF ([`pdf/`](pdf-offline.md)), KFX / AZW4 / Topaz, DRM Kindle files (`DOCUMENT_DRM`), Office, TXT, loose HTML, DjVu, audio/dictionary MOBI. Font-only EPUB `encryption.xml` is **not** DRM.

## Markup spans

One span per block (`p`, `h1`–`h6`, `li`, `blockquote`, `pre`, `td`). Same `sectionIndex` (+ `href`) on every span of that section.

| Field | Content |
|-------|---------|
| `utf16Start` / `utf16End` | Range in the buffer |
| `level` | `'block'` |
| `origin` | `'markup'` |
| `sectionIndex` | Reading order |
| `href` | EPUB path / FB2 id / MOBI `part-N` or `recindex:N` / archive path when present |
| `sourceImageBufferId` | empty |
| `quad` | Required schema: **null quad** `(0,0,…,0)`. AnnotatedView does not draw `markup` |
| `frameIndex` | `0` |
| `pageNumber` | unused |

Blocks joined with `\n\n`; `<br>` → `\n`; ruby keeps `rb`, drops `rt`/`rp`; `script` / `style` / `head` / `template` dropped. `alt` / `title` / `aria` do **not** count as text (scan chapters stay image-only).

## Types

- `DocumentFileFormat`, `DocumentImageFormat`, `DocumentTextFormat` — Container format reported by detection and the formats accepted by image and text extraction.
- `DocumentSectionKind`, `DocumentStructureSection` — Structural section discriminator and section record.
- `DocumentErrorCodeValue` — Union of the values in `DocumentErrorCode`.

## Errors

| Code | When |
|------|------|
| `DOCUMENT_ARCHIVE_DISABLED` | libarchive built out |
| `DOCUMENT_LEXBOR_DISABLED` | lexbor not linked (`sherpaOnnxEnableLexbor=true` / `SHERPA_ONNX_ENABLE_LEXBOR=1`); EPUB/MOBI HTML text |
| `DOCUMENT_UNSUPPORTED_FORMAT` | PDF, HTML file, KFX / AZW4 / Topaz / audio / dictionary MOBI, unknown |
| `DOCUMENT_DRM` | Content encryption / password-protected archive |
| `DOCUMENT_OPEN_FAILED` | Unreadable, non-seekable stream, or archive over **10 000** entries / **64 MiB** per file / **512 MiB** uncompressed |
| `DOCUMENT_NO_TEXT` | No markup in the whole document |
| `DOCUMENT_NO_IMAGES` | No image-only sections / no decodable image |
| `DOCUMENT_INVALID_ARGUMENT` | Bad source / missing or already populated `textOut` |
| `DOCUMENT_CANCELLED` | AbortSignal |
| `DOCUMENT_PARSE_FAILED` | Broken OPF / XHTML / FB2 / MOBI |
| `DOCUMENT_DETECT_FAILED` | `detectDocumentFormat`: native detection failed. |

### `DocumentErrorCode`

```ts
const DocumentErrorCode: Readonly<{
  ARCHIVE_DISABLED: 'DOCUMENT_ARCHIVE_DISABLED';
  LEXBOR_DISABLED: 'DOCUMENT_LEXBOR_DISABLED';
  UNSUPPORTED_FORMAT: 'DOCUMENT_UNSUPPORTED_FORMAT';
  DRM: 'DOCUMENT_DRM';
  OPEN_FAILED: 'DOCUMENT_OPEN_FAILED';
  NO_TEXT: 'DOCUMENT_NO_TEXT';
  NO_IMAGES: 'DOCUMENT_NO_IMAGES';
  INVALID_ARGUMENT: 'DOCUMENT_INVALID_ARGUMENT';
  CANCELLED: 'DOCUMENT_CANCELLED';
  PARSE_FAILED: 'DOCUMENT_PARSE_FAILED';
  DETECT_FAILED: 'DOCUMENT_DETECT_FAILED';
}>;
```

```ts
import { DocumentErrorCode } from 'react-native-sherpa-onnx/document';
const isUnsupported = error.code === DocumentErrorCode.UNSUPPORTED_FORMAT;
```

Use these values to branch on errors from document operations.

## See also

- [Reader API](reader.md)
- [Offline PDF](pdf-offline.md)
- [Offline OCR](ocr-offline.md)
- [ImageBuffer](imagebuffer-offline.md)
- [TextBuffer](textbuffer-offline.md)
- [Feature pipelines](feature-pipelines.md)
- [Disable libarchive](disable-libarchive.md)
- Example [Read aloud](../example/README.md#documents-read-aloud)
