# Download Manager

## Introduction

Unified model download and extraction API for public SDK usage.

**Import path:** `react-native-sherpa-onnx/download`

The current API is source-aware and supports built-in and custom providers.
Core goals:

- source-aware model discovery and install (`github_k2_fsa`, `github_xdcobra`, `huggingface`, custom providers)
- stable `DOWNLOAD_*` error contract
- retry disabled by default (opt-in via `requestPolicy`)
- unified model metadata via `layout + assets[]`

## Peer dependency

`react-native-sherpa-onnx` declares **`@dr.pogodin/react-native-fs`** as a peer dependency (file I/O for downloads and model storage).

Model downloads run in the **foreground** (while the app process is active). Interrupted downloads resume via HTTP **Range** from partial files on disk and `.download-state-*.json` state files. No separate background-downloader package is required.

## Model ids

Use **`ModelMeta.id`** from **`listModels(category, { source })`** after **`refreshModels(category, { source })`** (or **`getModelById`**).

For built-in GitHub sources, ids come from release assets (without archive extension). For `huggingface` and custom sources, ids come from the provider response.

### Built-in GitHub release tags

The following mapping is relevant when using the built-in GitHub providers (`github_k2_fsa` / `github_xdcobra`):

| `ModelCategory` | Release tag                                                                                                     |
| --------------- | --------------------------------------------------------------------------------------------------------------- |
| `Tts`           | [`tts-models`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/tts-models)                                   |
| `Stt`, `Vad`    | [`asr-models`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/asr-models)                                   |
| `Punctuation`   | [`punctuation-models`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/punctuation-models)                   |
| `Diarization`   | [`speaker-segmentation-models`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/speaker-segmentation-models) |
| `Enhancement`   | [`speech-enhancement-models`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/speech-enhancement-models)     |
| `Separation`    | [`source-separation-models`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/source-separation-models)       |
| `SpeakerEmbedding` | [`speaker-recongition-models`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/speaker-recongition-models) |
| `Qnn`           | [`asr-models-qnn-binary`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/asr-models-qnn-binary), [`-2`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/asr-models-qnn-binary-2), [`-3`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/asr-models-qnn-binary-3) (one release holds at most 1000 assets; the lists are merged, duplicate names once). Every `sherpa-onnx-qnn-<SoC>-binary-...` archive is listed, whatever its window naming. Each tag's `checksum.txt` is fetched and merged, and the asset's own digest comes first. Recognized archive names populate `ModelMeta.qnnRelease` |
| `Alignment`     | [`alignment-models`](https://github.com/XDcobra/react-native-sherpa-onnx/releases/tag/alignment-models)         |
| `Kws`           | [`kws-models`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/kws-models)                                   |
| `AudioTagging`  | [`audio-tagging-models`](https://github.com/k2-fsa/sherpa-onnx/releases/tag/audio-tagging-models)               |

`qnnRelease` contains the normalized `soc`, the `windowSec` when the name states a window, whether it says `streaming`, and the remaining model name in `stem`. Use `qnnReleaseMatchesDevice(model, info)` from `react-native-sherpa-onnx/download` with `getQnnDeviceInfo()` to filter before downloading. The release name is a hint. The [create pre-check](execution-providers.md#running-a-qnn-pack) verifies the pack's files and reports `model_mismatch` if the binaries fail the SoC check.

## Quick start

### 1) One call: ensure model is ready

```ts
import {
  ModelCategory,
  ensureModel,
  refreshModels,
  BUILTIN_SOURCE_IDS,
  type DownloadResult,
  type ModelMeta,
} from 'react-native-sherpa-onnx/download';

const source = BUILTIN_SOURCE_IDS.GITHUB_K2_FSA;

const models: ModelMeta[] = await refreshModels(ModelCategory.Stt, {
  source,
  forceRefresh: true,
});
console.log(models[0]?.id);

const ready: DownloadResult = await ensureModel(
  ModelCategory.Stt,
  'sherpa-onnx-whisper-tiny',
  {
    source,
    onProgress: (p) => console.log(p.phase, p.percent),
  }
);

console.log(ready.localPath);
```

### 2) Low-level download with explicit pause/resume

```ts
import {
  ModelCategory,
  downloadModel,
  PauseError,
  pauseDownload,
  resumeDownload,
  BUILTIN_SOURCE_IDS,
  type DownloadResult,
} from 'react-native-sherpa-onnx/download';

const source = BUILTIN_SOURCE_IDS.HUGGINGFACE;

const run = downloadModel(ModelCategory.Tts, 'vits-piper-en_US-lessac-medium', {
  source,
  onProgress: (p) => console.log(p.percent),
});

await pauseDownload(
  ModelCategory.Tts,
  'vits-piper-en_US-lessac-medium',
  source
);

try {
  await run;
} catch (error) {
  if (!(error instanceof PauseError)) {
    throw error;
  }
}

const finished: DownloadResult = await resumeDownload(
  ModelCategory.Tts,
  'vits-piper-en_US-lessac-medium',
  { source }
);

console.log(finished.localPath);
```

### 3) Extraction-only flow (archive already on disk)

```ts
import {
  ModelCategory,
  extractModel,
  PauseError,
  pauseExtraction,
  resumeExtraction,
  BUILTIN_SOURCE_IDS,
  type DownloadResult,
} from 'react-native-sherpa-onnx/download';

const source = BUILTIN_SOURCE_IDS.GITHUB_K2_FSA;

const extraction = extractModel(ModelCategory.Stt, 'sherpa-onnx-whisper-tiny', {
  source,
});

await pauseExtraction(ModelCategory.Stt, 'sherpa-onnx-whisper-tiny', source);

try {
  await extraction;
} catch (error) {
  if (!(error instanceof PauseError)) {
    throw error;
  }
}

const unpacked: DownloadResult = await resumeExtraction(
  ModelCategory.Stt,
  'sherpa-onnx-whisper-tiny',
  { source }
);

console.log(unpacked.localPath);
```

### 4) Switch source defaults and configure headers/token

```ts
import {
  ModelCategory,
  BUILTIN_SOURCE_IDS,
  configureSource,
  setDefaultSourceForCategory,
  getDefaultSourceForCategory,
} from 'react-native-sherpa-onnx/download';

configureSource(BUILTIN_SOURCE_IDS.HUGGINGFACE, {
  token: process.env.HF_TOKEN,
  tokenScheme: 'Bearer',
  headers: {
    'X-Custom-Header': 'value',
  },
  requestPolicy: {
    retries: 1,
    initialDelayMs: 300,
    maxDelayMs: 1200,
  },
});

setDefaultSourceForCategory(ModelCategory.Stt, BUILTIN_SOURCE_IDS.HUGGINGFACE);
console.log(getDefaultSourceForCategory(ModelCategory.Stt));
```

### 5) Register a custom source provider

```ts
import {
  ModelCategory,
  registerSource,
  type SourceProvider,
  type SourceModel,
} from 'react-native-sherpa-onnx/download';

const customMirror: SourceProvider = {
  id: 'custom_mirror',
  label: 'Custom Mirror',
  supportsCategory(category) {
    return category === ModelCategory.Stt;
  },
  async listModels(category, ctx): Promise<SourceModel[]> {
    const response = await fetch('https://mirror.example.com/stt/models', {
      headers: ctx.headers,
      signal: ctx.signal,
    });
    const body = await response.json();
    return body.models as SourceModel[];
  },
};

registerSource(customMirror);
```

## Setup (iOS & Android)

| Topic   | Requirement                                      |
| ------- | ------------------------------------------------ |
| Android | No extra download permissions beyond network     |
| iOS     | Downloads run in-process while the app is active |

Downloads run in the **foreground** while your app process is active. If the user leaves the app or the OS stops the process, the transfer pauses; partial files and `.download-state-*.json` on disk allow **resume with HTTP Range** when the user returns and starts the download again. No separate background-downloader package is required.

### Configure download manager (optional)

```ts
import { configureDownloadManager } from 'react-native-sherpa-onnx/download';

configureDownloadManager({
  maxParallelDownloads: 3, // multi-asset HF folder layouts
});
```

### Storage

Downloaded artifacts are grouped by source under `getModelsBaseDir(category)`. The category root is normally `/Documents/sherpa-onnx/models/<category>`. QNN context binaries are bound to a device's SoC, so the `Qnn` category uses storage excluded from backup and device transfer.

- Android uses `noBackupFilesDir/sherpa-onnx/models/qnn`.
- iOS uses `Library/Application Support/sherpa-onnx-nobackup/models/qnn` with `NSURLIsExcludedFromBackupKey` set on the `sherpa-onnx-nobackup` root. If setting the flag fails, the SDK logs a warning, keeps the directory usable and retries when native constants are requested again.

The first asynchronous QNN storage operation migrates legacy packs from Documents by rename. If a move fails, the Download Manager logs the failure and keeps using the existing path for the affected model. `purgeAll` includes QNN models and incomplete downloads in both locations.

`getModelsBaseDir(Qnn)` and `getSourceModelsBaseDir(Qnn, sourceId)` return the destination in no-backup storage. `getModelDir(Qnn, id, sourceId)` also returns that destination before migration runs and can return a Documents path once the SDK has located a legacy pack there. These synchronous helpers do not start migration or verify an install. If an app has saved absolute QNN paths, keep the model ID and source ID and resolve the path again with `await getModelPath(ModelCategory.Qnn, id, { source: sourceId })` before use. It waits for migration and resolves the installed model in either location.

#### Source-aware storage layout

Each `sources/<sourceId>/` directory contains the model folder with its manifest and ready marker, any downloaded archive, temporary `.tmp-<modelId>-*` folders, `.download-state-<modelId>.json`, `.extraction-state-<modelId>.json` and the failed-download record. Delete, cancel, LRU cleanup and `purgeAll` manage these artifacts. The Download Manager never touches `/Documents/models/<id>`, where `resolveAssetPath` materializes bundled assets and where apps can keep models they extract themselves.

### Retry policy

Retries are off by default.

If needed, set retries per request:

```ts
import {
  refreshModels,
  ModelCategory,
} from 'react-native-sherpa-onnx/download';

await refreshModels(ModelCategory.Stt, {
  source: 'default',
  requestPolicy: {
    retries: 2,
    initialDelayMs: 300,
    maxDelayMs: 1200,
  },
});
```

### Request timeout

Every metadata request (model listing, GitHub release/tag lookups, `checksum.txt`, Hugging Face digest lookups) is bounded by `requestPolicy.timeoutMs`, default `30000` ms. React Native's `fetch` has no timeout of its own, so without a bound an offline network would hang forever. A timeout fails with `DOWNLOAD_NETWORK_FAILED` (message `request timed out after N ms`) and is retried when `retries` is set. A user abort via `signal` stays `DOWNLOAD_CANCELLED`.

```ts
configureSource('huggingface', { requestPolicy: { timeoutMs: 10000 } }); // per source
await refreshModels(ModelCategory.Stt, { requestPolicy: { timeoutMs: 60000 } }); // per call
```

Pass `timeoutMs: 0` to disable the bound. The bound covers the wait for the response headers; it does not apply to the model file transfer itself, which has its own native stall handling.

## API reference

Each function below includes a one-line TypeScript signature (exported names match `react-native-sherpa-onnx/download`).

Most read/write operations accept optional source selection:

- `options.source?: string | 'default'` or
- explicit `source?: string | 'default'` positional argument for pause/delete helpers.

`'default'` (or no `source`) means the category's default source. Functions that take a model id (`isModelDownloaded`, `getModelPath`, `updateModelLastUsed`, `deleteModel`) look up where the model is installed: the default source first, then any other source, because `ensureModel` can install from another source when the default does not list the model. An explicit source id is exact. The path helpers `getModelDir` and `getSourceModelsBaseDir` need the concrete source id (`ModelMeta.sourceId`).

## High-Level API

### `ensureModel(category, modelId, options?)`

```ts
function ensureModel(
  category: ModelCategory,
  id: string,
  opts?: DownloadOptions
): Promise<DownloadResult>;
```

One-call flow: ready check → resume extraction → resume download → extract archive → download. Integrity: see [table](#integrity-download--extractmodel).

### espeak-ng-data is not kept

The SDK does not read `espeak-ng-data` (it is GPL data, about 20 MB unpacked), so downloads leave it out:

- **Hugging Face folder models:** files under `espeak-ng-data/` are not in the asset list, so sizes, progress and checksums only cover what is downloaded.
- **Archives:** the extraction is native and writes every entry; right after it the download empties the pack's top-level `espeak-ng-data/` and keeps the empty directory. The archive checksum is unchanged. Archives you extract yourself with `extractArchive` are not touched.

## Registry

### `qnnReleaseMatchesDevice(model, info)`

```ts
function qnnReleaseMatchesDevice(
  model: Pick<ModelMeta, 'qnnRelease'>,
  info: Pick<QnnDeviceInfo, 'eligible' | 'soc' | 'reason'>
): boolean;
```

Use the release-name hint to filter the QNN catalog before downloading. The helper requires an eligible device and an exact normalized SoC match. The [create pre-check](execution-providers.md#running-a-qnn-pack) verifies the binaries.

```ts
const info = await getQnnDeviceInfo(); // react-native-sherpa-onnx/provider
const candidates = models.filter((model) => qnnReleaseMatchesDevice(model, info));
```

### `refreshModels(category, options?)`

```ts
function refreshModels(
  category: ModelCategory,
  options?: {
    forceRefresh?: boolean;
    cacheTtlMinutes?: number;
    signal?: AbortSignal;
    requestPolicy?: RequestPolicy;
    source?: string | 'default';
  }
): Promise<ModelMeta[]>;
```

Fetches remote source metadata and updates cache.

### `listModels(category, options?)`

```ts
function listModels(
  category: ModelCategory,
  options?: SourceSelectorOptions
): Promise<ModelMeta[]>;
```

Reads cached model list for one category and source. It never fetches; call `refreshModels` to update the cache (a cache older than the TTL, 24 h by default, is refetched on the next `refreshModels`; if that fails the cached list is returned as fallback).

The detect fields of each entry (`modelType`, `languages`, `quantization`, `sizeTier`, `isStreaming`) are derived again from the model id with the current detect when the cache file was written with another derivation revision (`CATALOG_DERIVATION_REVISION`, exported from `react-native-sherpa-onnx/download`), so a cache written by an older SDK version never keeps outdated values. The re-derived cache is written back once; a file with the current revision is read as is. Entries the current detect does not recognise, and entries of the `huggingface` source (which declares them itself), keep their stored values.

### `getModelById(category, modelId, options?)`

```ts
function getModelById(
  category: ModelCategory,
  modelId: string,
  options?: SourceSelectorOptions
): Promise<ModelMeta | null>;
```

Returns one model from cache or `null`.

### `getModelsCacheStatus(category, options?)`

```ts
function getModelsCacheStatus(
  category: ModelCategory,
  options?: SourceSelectorOptions
): Promise<CacheStatus>;
```

Returns cache timestamp metadata for one category/source. A cache that is not loaded yet is answered from the start of the file without parsing it.

### `clearModelsCache(category, options?)`

```ts
function clearModelsCache(
  category: ModelCategory,
  options?: SourceSelectorOptions
): Promise<void>;
```

Deletes local cache for one category and optionally one source.

## Lexicons

Upstream removed espeak-ng, so VITS/Piper, Mimic3, Matcha, Kokoro, Kitten and ZipVoice turn words into tokens only through lexicon files; a word that is in none of the loaded lexicons is skipped. The SDK does not decide which lexicon a model needs. It lists the lexicons a source publishes, downloads one into a folder shared by all models, and lets you pass it when the model starts ([`lexicon` init option](tts-offline.md#lexicons)). Your app maps models to lexicons, downloads them when needed and deletes them when no model uses them.

```mermaid
flowchart LR
  A[refreshLexicons] --> B[listLexicons]
  B --> C[downloadLexicon]
  C --> D[getLexiconPath]
  D --> E["createTts({ lexicon })"]
```

Lexicons come from the `lexicon-<id>.txt` assets of the source's TTS release (`github_k2_fsa`: `tts-models`; today `lexicon-en-us.txt`, `lexicon-vi.txt`, `lexicon-zh-g2pw.txt`). The catalog uses the same cache, TTL and `source` option as the model catalog. A source that publishes no lexicons fails with `DOWNLOAD_SOURCE_LIST_FAILED`.

Files are stored in `/Documents/sherpa-onnx/lexicons/sources/<sourceId>/<fileName>`, one copy for all models. `deleteModel` and `purgeAll` do not touch them.

### `refreshLexicons(options?)`

```ts
function refreshLexicons(options?: {
  source?: string | 'default';
  forceRefresh?: boolean;
  cacheTtlMinutes?: number;
  signal?: AbortSignal;
}): Promise<LexiconMeta[]>;
```

Fetches the lexicon assets of the source and caches them (like [`refreshModels`](#refreshmodelscategory-options)).

```ts
const lexicons = await refreshLexicons({ forceRefresh: true });
```

### `listLexicons(options?)`

```ts
function listLexicons(options?: { source?: string | 'default' }): Promise<LexiconMeta[]>;
```

Cached catalog, no network (empty until `refreshLexicons` ran). `LexiconMeta`: `fileName`, `sourceId`, `languageId` (raw id of `lexicon-<id>.txt`, e.g. `en-us`, `vi`, `zh-g2pw`), `language?` and `region?` (set only when the id is a language or language-region pair: `en-us` gives `en` / `US`), `url`, `bytes?`, `sha256?`.

```ts
const vi = (await listLexicons()).find((l) => l.language === 'vi');
```

### `getLexiconsCacheStatus(options?)`

```ts
function getLexiconsCacheStatus(options?: { source?: string | 'default' }): Promise<CacheStatus>;
```

When the lexicon catalog was last fetched (`lastUpdated`, `null` before the first refresh).

### `downloadLexicon(fileName, options?)`

```ts
function downloadLexicon(
  fileName: string,
  options?: {
    source?: string | 'default';
    onProgress?: (progress: Progress) => void;
    signal?: AbortSignal;
    overwrite?: boolean;
    verifyChecksum?: boolean;
    onChecksumMismatch?: (info: ChecksumMismatchInfo) => Promise<boolean>;
  }
): Promise<{ fileName: string; path: string; downloaded: boolean }>;
```

Downloads one lexicon into the shared folder. The catalog is refreshed once when it does not list `fileName`. Checks free disk space first, reports `onProgress`, cancels through `signal`, verifies size and SHA-256 and moves the file into place only when both passed, so a lexicon in the folder is always complete. A file that is already there is kept (`downloaded: false`) unless `overwrite` is set.

Errors: `DOWNLOAD_LEXICON_NOT_FOUND` (the source publishes no such file), `DOWNLOAD_DISK_SPACE_INSUFFICIENT`, `DOWNLOAD_INTEGRITY_TRUNCATED`, `DOWNLOAD_INTEGRITY_CHECKSUM_MISMATCH`, the source errors of the catalog fetch, and an `AbortError` after cancel.

```ts
const { path } = await downloadLexicon('lexicon-vi.txt', { onProgress: (p) => setPct(p.percent) });
```

### `listDownloadedLexicons(options?)`

```ts
function listDownloadedLexicons(options?: { source?: string | 'default' }): Promise<DownloadedLexicon[]>;
```

Lexicons in the shared folder: `fileName`, `sourceId`, `path`, `sizeBytes`, `languageId`, `language?`, `region?`.

### `getLexiconPath(fileName, options?)`

```ts
function getLexiconPath(fileName: string, options?: { source?: string | 'default' }): Promise<string | null>;
```

Local path of a downloaded lexicon, `null` when it is not downloaded. Pass it to the TTS init option `lexicon` as `{ kind: 'fs', path }`.

### `deleteLexicon(fileName, options?)`

```ts
function deleteLexicon(fileName: string, options?: { source?: string | 'default' }): Promise<boolean>;
```

Deletes a downloaded lexicon; resolves `false` when it was not there. The SDK does not track which model uses a lexicon: keep your own reference count and delete only when no model needs the file.

## Sources

### Source registry and defaults

```ts
registerSource(provider: SourceProvider): void;
unregisterSource(sourceId: string): void;
getSource(sourceId: string): SourceProvider;
tryGetSource(sourceId: string): SourceProvider | undefined;
listSources(): SourceProvider[];
listBuiltinSources(): SourceProvider[];
setDefaultSourceForCategory(category: ModelCategory, sourceId: string): void;
getDefaultSourceForCategory(category: ModelCategory): string;
ensureBuiltinSourcesRegistered(): void;
```

### Source configuration and fetch helpers

```ts
configureSource(sourceId: string, config: SourceConfig): void;
getSourceConfig(sourceId: string): Readonly<SourceConfig>;
buildSourceFetchContext(sourceId: string, provider: SourceProvider, options?): SourceFetchContext;
sourceFetch(url: string, ctx: SourceFetchContext, options?: SourceFetchOptions): Promise<SourceFetchResult>;
```

`sourceFetch` applies `requestPolicy.timeoutMs` (default `DEFAULT_REQUEST_TIMEOUT_MS` = 30000 ms, `0` disables) and throws `DOWNLOAD_NETWORK_FAILED` on timeout. Aborting during a retry delay cancels it immediately and returns `DOWNLOAD_CANCELLED`. See [Request timeout](#request-timeout).

### `resolveHuggingFaceRepoDigests(repo, options?)`

```ts
function resolveHuggingFaceRepoDigests(
  repo: string,
  options?: { revision?: string; signal?: AbortSignal; sourceId?: string; requestPolicy?: RequestPolicy }
): Promise<Map<string, HfFileDigest>>;
```

```ts
const digests = await resolveHuggingFaceRepoDigests('org/repo', { requestPolicy: { timeoutMs: 10000 } });
```

Fetches Hub metadata and returns digests keyed by file name. Bounded by the default request timeout; override with `requestPolicy.timeoutMs`.

### Built-ins

```ts
BUILTIN_SOURCE_IDS;
configureHuggingFaceSource(config: HuggingFaceSourceConfig): void;
getHuggingFaceSourceConfig(): Readonly<HuggingFaceSourceConfig>;
```

Built-in source ids:

- `github_k2_fsa`
- `github_xdcobra`
- `huggingface`

## Building a model library from Hugging Face

Use these helpers with [custom providers](#sources) when the app owns repository discovery, asset selection, or cached metadata. For a list of known repositories with SDK-managed metadata lookup, use `configureHuggingFaceSource`.

### `buildHuggingFaceSourceModels(category, repoNames, options)`

```ts
function buildHuggingFaceSourceModels(
  category: ModelCategory,
  repoNames: Iterable<string>,
  options: BuildHuggingFaceSourceModelsOptions
): Promise<SourceModel[]>;
```

```ts
const models = await buildHuggingFaceSourceModels(ModelCategory.Stt, repoNames,
  { owner: 'org', detectResults, resolveAssets: (repo) => cachedAssets(repo) });
```

Builds folder-layout `SourceModel` entries from unqualified repository names. Uses name-only detection to select the requested category and add metadata, skips unsupported hardware hits and empty asset lists, and preserves repository order. Pass the results of `detectModelsBatch` in the same order to share a detection pass across category slices. `resolveAssets` receives the qualified repository ID and the repository name.

### `buildHuggingFaceFolderAssets(fullRepo, revision, files)`

```ts
function buildHuggingFaceFolderAssets(
  fullRepo: string,
  revision: string,
  files: readonly HuggingFaceFile[]
): SourceAssetEntry[];
```

```ts
const assets = buildHuggingFaceFolderAssets('org/model', 'main', metadata.siblings);
```

Converts Hub file metadata to folder assets using repository-relative paths, byte sizes and LFS digests when present. Filter `files` first to implement an app-specific selection. Directory entries, Git metadata under `.git/`, and `espeak-ng-data/` are excluded. Invalid file paths throw `DOWNLOAD_INVALID_ARGUMENT`.

### `getHuggingFaceFileUrl(fullRepo, revision, relativePath)`

```ts
function getHuggingFaceFileUrl(fullRepo: string, revision: string, relativePath: string): string;
```

```ts
const url = getHuggingFaceFileUrl('org/model', 'main', 'onnx/model int8.onnx');
```

Builds a download URL for a file in an `owner/repo` repository. The revision and path components are encoded. Use a commit revision to pin the URL to a specific version.

### `formatModelDisplayName(modelId)`

```ts
function formatModelDisplayName(modelId: string): string;
```

```ts
const title = formatModelDisplayName('sherpa-onnx-whisper-small');
```

Formats a model ID for display using the same naming convention as SDK source entries. Prefer a display name supplied by the source when one is available.

### `isWhisperLanguageIdModelName(modelId)`

```ts
function isWhisperLanguageIdModelName(modelId: string): boolean;
```

```ts
const languageIdCandidates = ids.filter(isWhisperLanguageIdModelName);
```

Applies the download catalog’s multilingual Whisper name rule to an app-owned catalog or folder list. For a local pack, use `detectLanguageIdModel` to validate its files.

- `BuildHuggingFaceSourceModelsOptions` takes an `owner`, a `resolveAssets` callback, and optional ordered `detectResults`.
- `HuggingFaceFile` describes a Hub file entry with `rfilename`, optional `size`, and optional LFS metadata.

## Integrity (download / extractModel)

Automatic checks before/around unpack. A digest the source reports for the asset itself (GitHub release asset `digest`, HF LFS) is used first; the release `checksum.txt` only fills assets without one, because it goes stale when an asset is re-uploaded.

| Check | When | Opt-out |
| --- | --- | --- |
| Archive size vs its asset `bytes` | size known and on-disk size smaller | none |
| [`probeArchiveIntegrity`](extraction.md#probearchiveintegrityfilepath-options) | path ends with `.tar.bz2` / `.tar.zst` / `.tar.gz` / `.tar.xz` | `enableIntegrityProbe: false` |
| SHA-256 vs `model.sha256` | digest known | `verifyChecksum: false` |
| SHA-256 of a [lexicon](#lexicons) vs its catalog `sha256` | digest known | `verifyChecksum: false` |

On a SHA-256 mismatch the model's entry is reloaded from its source once (bypassing the catalog cache). If the source replaced the file and the download matches the new digest, it is accepted; otherwise it is rejected as before.

Related options: `verifyChecksum?`, `enableIntegrityProbe?`, `onChecksumMismatch?`, `deleteArchiveAfterExtract?`, `showExtractionNotifications?` (Android only).

## Download

### `downloadModel(category, modelId, options?)`

```ts
function downloadModel(
  category: ModelCategory,
  id: string,
  options?: DownloadOptions
): Promise<DownloadResult>;
```

Starts model download and post-processing (integrity table above).

### `pauseDownload(category, modelId, source?)`

```ts
function pauseDownload(
  category: ModelCategory,
  id: string,
  source?: string | 'default'
): Promise<void>;
```

Pauses an active download and keeps partial bytes for resume.

### `resumeDownload(category, modelId, options?)`

```ts
function resumeDownload(
  category: ModelCategory,
  id: string,
  options?: DownloadOptions
): Promise<DownloadResult>;
```

Resumes a paused/interrupted download. For a failed download (`phase: 'failed'`, see below) it continues from the entry's `retryFrom` step. Nothing is retried unless you call it.

```ts
const failed = (await getIncompleteDownloads(cat)).find((d) => d.phase === 'failed');
if (failed) await resumeDownload(cat, failed.modelId, { source: failed.sourceId });
```

### `getIncompleteDownloads(category, options?)`

```ts
function getIncompleteDownloads(
  category: ModelCategory,
  options?: { source?: string | 'default' }
): Promise<IncompleteDownload[]>;
```

Lists paused/interrupted downloads and downloads whose post-download processing failed in one category/source. Discriminate on `phase`:

- `'downloading'` — paused or interrupted download (`InterruptedDownload`: `startedAt`, `downloadPath`, `bytesDownloaded?`, `totalBytes?`).
- `'failed'` — `FailedDownload`: `failedStep`, `errorCode` (a `DOWNLOAD_*` code), `message`, `retryFrom`, `failedAt`, plus `modelId`, `sourceId`, `model`.

```ts
for (const d of await getIncompleteDownloads(cat)) {
  if (d.phase === 'failed') show(d.modelId, d.errorCode, d.retryFrom);
}
```

The failure is stored in a small record next to the download state, so it survives an app restart. Pause and cancel are not failures and keep today's behavior; a network failure during the transfer stays a resumable `'downloading'` entry.

#### Failed step → what stays → `retryFrom`

On a failure the SDK keeps only what the retry step needs and deletes the rest.

| `failedStep`  | Cause                                                   | Stays on disk                                  | `retryFrom` |
| ------------- | ------------------------------------------------------- | ---------------------------------------------- | ----------- |
| `extract`     | truncated archive, extraction error                     | nothing                                        | `download`  |
| `checksum`    | SHA-256 mismatch (extraction stream or file)            | nothing                                        | `download`  |
| `validate`    | extracted files fail validation                         | nothing                                        | `download`  |
| `finalize`    | ready marker or manifest could not be written           | extracted model directory                      | `finish`    |

- `download`: a retry starts a fresh download and first reloads the model's catalog entry from its source (new digest if the file was replaced).
- `finish`: a retry only writes the ready marker and the manifest; the archive is not needed and is deleted (kept only with `deleteArchiveAfterExtract: false`).
- A failed extraction is not told apart from a corrupt archive, so it always retries from `download`.
- A successful retry, `deleteIncompleteDownload`, `deleteModel` or a new `downloadModel` (also with `overwrite`) removes the record. A failed retry writes a fresh one.

### `deleteIncompleteDownload(category, modelId, source?)`

```ts
function deleteIncompleteDownload(
  category: ModelCategory,
  id: string,
  source?: string | 'default'
): Promise<void>;
```

Removes partial download artifacts, state and the failure record of a failed download.

## Downloading to an app-owned path

Use these functions when the app owns the destination and staging lifecycle. `downloadModel` handles the SDK catalog cache and its post-processing.

### `createForegroundDownloadTask(options)`

```ts
function createForegroundDownloadTask(options: {
  id: string;
  url: string;
  destination: string;
  headers?: Record<string, string>;
}): ForegroundDownloadTask;
```

```ts
const task = createForegroundDownloadTask({ id: taskId, url, destination });
task.progress(onProgress).done(onComplete).error(onFailure).start();
```

Starts a native foreground transfer after handlers have been attached and `start()` is called. Use a unique ID for each active task and provide a writable absolute path with an existing parent directory. Stop the task if you abandon it. The app owns retries, checksum checks, and cleanup of partial files.

### `runDownloadJobs(indices, limit, worker)`

```ts
function runDownloadJobs(
  indices: readonly number[],
  limit: number,
  worker: (index: number) => Promise<void>
): Promise<void>;
```

```ts
await runDownloadJobs(files.map((_, index) => index), 3, downloadFileAt);
```

Runs up to `limit` app-owned jobs at once. On the first worker rejection, it stops taking new jobs, waits for active jobs to settle, then rejects with the original error. Use a positive integer limit. A worker can resolve after downloading and verifying its file.

### `verifyFileSha256(filePath, expectedChecksum, onProgress?)`

```ts
function verifyFileSha256(
  filePath: string,
  expectedChecksum: string,
  onProgress?: (bytesProcessed: number, totalBytes: number, percent: number) => void
): Promise<FileSha256VerificationResult>;
```

```ts
const check = await verifyFileSha256(destination, expectedSha256);
if (!check.success) throw new Error(check.message);
```

Compares the SHA-256 of a local file with the expected hexadecimal digest, ignoring letter case. A mismatch or a read failure is returned as `success: false` with a download error code and message. The optional progress callback reports completion of hashing.

- `ForegroundDownloadTask` is the transfer handle with `start`, `stop`, `pause`, `resume`, and chainable event handlers.
- `FileSha256VerificationResult` contains `success`, with optional `error` and `message`.

## Extraction

### `extractModel(category, modelId, options?)`

```ts
function extractModel(
  category: ModelCategory,
  id: string,
  options?: ExtractOptions
): Promise<DownloadResult>;
```

Starts extraction from an already available archive (same integrity checks as download).

### `pauseExtraction(category, modelId, source?)`

```ts
function pauseExtraction(
  category: ModelCategory,
  id: string,
  source?: string | 'default'
): Promise<void>;
```

Pauses active extraction and keeps resume metadata.

### `resumeExtraction(category, modelId, options?)`

```ts
function resumeExtraction(
  category: ModelCategory,
  id: string,
  options?: ExtractOptions
): Promise<DownloadResult>;
```

Resumes paused/incomplete extraction.

### `getIncompleteExtractions(category, options?)`

```ts
function getIncompleteExtractions(
  category: ModelCategory,
  options?: { source?: string | 'default' }
): Promise<ExtractionState[]>;
```

Lists interrupted extractions in one category/source.

### `deleteIncompleteExtraction(category, modelId, source?)`

```ts
function deleteIncompleteExtraction(
  category: ModelCategory,
  id: string,
  source?: string | 'default'
): Promise<void>;
```

Removes extraction state and partial output.

## Local Models

### `isModelDownloaded(category, modelId, options?)`

```ts
function isModelDownloaded(
  category: ModelCategory,
  id: string,
  options?: SourceSelectorOptions
): Promise<boolean>;
```

Checks whether a model is fully ready.

### `getModelPath(category, modelId, options?)`

```ts
function getModelPath(
  category: ModelCategory,
  id: string,
  options?: SourceSelectorOptions
): Promise<string | null>;
```

Returns resolved local path for model initialization, or `null` when the model is not installed. Without `source` (or with `'default'`) it finds the model in whichever source it was installed from, so `getModelPath(category, id)` right after `ensureModel(category, id)` returns the same path as `ensureModel(...).localPath`.

### `listDownloadedModels(category, options?)`

```ts
function listDownloadedModels(
  category: ModelCategory,
  options?: SourceSelectorOptions
): Promise<ModelMeta[]>;
```

Lists downloaded models. The detect fields (`modelType`, `isStreaming`, ...) are derived from the model id with the current detect, not read from the `manifest.json` written at install time; an installed model from an older SDK version therefore needs no reinstall.

### `listDownloadedModelsWithMetadata(category, options?)`

```ts
function listDownloadedModelsWithMetadata(
  category: ModelCategory,
  options?: SourceSelectorOptions
): Promise<ModelWithMetadata[]>;
```

Lists installed models with manifest metadata. Like `listDownloadedModels`, it derives the detect fields (`isStreaming`, `modelType`, ...) from the model id with the current detect instead of trusting the copy stored in `manifest.json` at install time, so models installed by an older SDK version read correctly without reinstalling.

### `deleteModel(category, modelId, source?)`

```ts
function deleteModel(
  category: ModelCategory,
  id: string,
  source?: string | 'default'
): Promise<void>;
```

Deletes a fully downloaded model and local artifacts. A model id is one folder name: an id that is empty, `.` or `..`, or contains `/`, `\` or a NUL character rejects with `DOWNLOAD_INVALID_ARGUMENT` before anything is deleted (`getModelDir` checks the same).

### `updateModelLastUsed(category, modelId, options?)`

```ts
function updateModelLastUsed(
  category: ModelCategory,
  id: string,
  options?: SourceSelectorOptions
): Promise<void>;
```

Updates `lastUsed` timestamp in model manifest.

### `cleanupLeastRecentlyUsed(category, options?)`

```ts
function cleanupLeastRecentlyUsed(
  category: ModelCategory,
  options?: {
    targetBytes?: number;
    maxModelsToDelete?: number;
    keepCount?: number;
    source?: string | 'default';
  }
): Promise<string[]>;
```

Deletes least-recently-used models for one category/source.

## Bulk Operations

### `purgeAll(options?)`

```ts
function purgeAll(options?: {
  protectKeys?: ReadonlySet<string>;
}): Promise<PurgeAllResult>;
```

Deletes complete and incomplete artifacts across the sources on disk, including source folders with no installed models. Protected model keys are skipped. Purge checks both legacy and no-backup QNN storage. If QNN storage fails, the purge finishes the other categories and then rejects with the QNN error.

### `getProtectedKeys()`

```ts
function getProtectedKeys(): Promise<ReadonlySet<string>>;
```

Returns operation keys that must not be removed by bulk cleanup.

## Events

### `onProgress(listener)`

```ts
function onProgress(listener: DownloadProgressListener): () => void;
```

Subscribes to progress updates; returns unsubscribe function.

### `onModelsListUpdated(listener)`

```ts
function onModelsListUpdated(listener: ModelsListUpdatedListener): () => void;
```

Subscribes to registry updates; returns unsubscribe function.

## Configuration & Utilities

### `configureDownloadManager(options)`

```ts
function configureDownloadManager(options?: {
  maxParallelDownloads?: number;
}): void;
```

Sets parallel download limit for multi-asset folder layouts.

### `checkDiskSpace(requiredBytes)`

```ts
function checkDiskSpace(requiredBytes: number): Promise<DiskSpaceCheckResult>;
```

Checks free space on the app documents volume, where the SDK stores downloads, with a 20% buffer. On iOS, the filesystem provider reports `NSFileSystemFreeSize`, which can exclude reclaimable space. A failed or invalid query logs a warning and allows the download to proceed. A valid reading below the threshold returns `success: false` with `error: 'DOWNLOAD_DISK_SPACE_INSUFFICIENT'` and a message. The downloader can also report the same code if a native write runs out of space.

### `getStorageBasePath()`

```ts
function getStorageBasePath(): Promise<string>;
```

Returns the app's Documents directory. Use `getModelsBaseDir(ModelCategory.Qnn)` for the QNN no-backup directory.

## Types and constants

```ts
import {
  ModelCategory,
  BUILTIN_SOURCE_IDS,
  SUPPORTED_ARCHIVE_FORMATS,
  PauseError,
  DownloadError,
  isPauseError,
  isPauseCompatibleError,
  isDownloadError,
  isDownloadErrorCode,
  isActiveExtractionPhase,
  isArchiveLayout,
  isFolderLayout,
  isSupportedArchiveFormat,
} from 'react-native-sherpa-onnx/download';

import type {
  ModelMeta,
  QnnRelease,
  Progress,
  ProgressPhase,
  DownloadOptions,
  DownloadResult,
  DownloadState,
  ExtractOptions,
  ExtractionState,
  ModelWithMetadata,
  CacheStatus,
  ChecksumMismatchInfo,
  BuiltinSourceId,
  SourceProvider,
  SourceModel,
  SourceAssetLayout,
  SourceAssetEntry,
  SourceArchiveFormat,
  SourceFetchContext,
  SourceFetchOptions,
  SourceFetchResult,
  SourceConfig,
  RequestPolicy,
  DownloadErrorCode,
} from 'react-native-sherpa-onnx/download';
```

```ts
type ModelMeta = {
  id: string;
  displayName: string;
  sourceId: string;
  layout: SourceAssetLayout;
  assets: SourceAssetEntry[];
  /** Total download size of every asset. */
  bytes: number;
  sha256?: string;
  category: ModelCategory;
  modelType?: string;
  languages?: string[];
  qnnRelease?: QnnRelease;
  // …
};

type Progress = {
  bytesProcessed: number;
  totalBytes: number;
  percent: number;
  phase: ProgressPhase;
  archiveEntryIndex?: number;
  assetIndex?: number;
  assetCount?: number;
};

type DownloadOptions = {
  source?: string | 'default';
  onProgress?: (progress: Progress) => void;
  signal?: AbortSignal;
  overwrite?: boolean;
  verifyChecksum?: boolean;
  onChecksumMismatch?: (info: ChecksumMismatchInfo) => Promise<boolean>;
  deleteArchiveAfterExtract?: boolean;
  enableIntegrityProbe?: boolean;
  showExtractionNotifications?: boolean;
};

type ExtractOptions = Omit<DownloadOptions, 'overwrite'>;

type DownloadResult = { modelId: string; localPath: string };

type SourceAssetLayout =
  | { kind: 'archive'; format: SourceArchiveFormat; extract: boolean }
  | { kind: 'folder'; format: 'none'; extract: false };

type SourceAssetEntry = {
  relativePath: string;
  url: string;
  bytes?: number;
  sha256?: string;
};

type SourceArchiveFormat = 'tar.bz2' | 'tar.gz' | 'tar.xz' | 'tar.zst';

type ChecksumMismatchInfo = {
  category: ModelCategory;
  modelId: string;
  filePath: string;
  expected?: string;
  actual?: string;
  reason: 'DOWNLOAD_CHECKSUM_MISMATCH' | 'DOWNLOAD_CHECKSUM_FAILED';
};
```

### Additional exported types

- `DiskSpaceCheckResult` — Result of the disk-space preflight, with `success` and optional `error` and `message`.
- `SourceSelectorOptions` — Selects a named source or the default for registry and local-model operations.
- `ChecksumMismatchReason` — Reason field in a `ChecksumMismatchInfo` record.
- `DownloadFailedStep`, `DownloadResumeFrom` — Stage that failed and where a download can resume.
- `RefreshModelsOptions`, `DownloadManagerConfig` — Options for `refreshModels` and `configureDownloadManager`, respectively.
- `DownloadErrorMetadata` — Optional error details for `DownloadError`.
- `HuggingFaceRepoSpec` — Repository description accepted by the Hugging Face source configuration.
- `DownloadLexiconOptions`, `DownloadLexiconResult` — Options and result for downloading a lexicon.
- `LexiconCatalogOptions`, `RefreshLexiconsOptions` — Options for listing and refreshing the lexicon catalog.

## Error codes

- Import `DownloadErrorCode` as a type from `react-native-sherpa-onnx/download` for the corresponding code strings. The union includes source and download-task errors. The `isDownloadErrorCode` guard checks both sets.

| Code                                   | Meaning                                          |
| -------------------------------------- | ------------------------------------------------ |
| `DOWNLOAD_UNKNOWN_SOURCE`              | Source id not registered                         |
| `DOWNLOAD_SOURCE_LIST_FAILED`          | Source cannot list models for requested category |
| `DOWNLOAD_SOURCE_AUTH_FAILED`          | Auth/token failure for source request            |
| `DOWNLOAD_NETWORK_FAILED`              | Network/transport failure or request timeout during source fetch |
| `DOWNLOAD_HTTP_STATUS`                 | Non-success HTTP status from remote              |
| `DOWNLOAD_INTEGRITY_CHECKSUM_MISMATCH` | Hash mismatch after transfer (GH `checksum.txt` / HF LFS digest when present) |
| `DOWNLOAD_INTEGRITY_TRUNCATED`         | Undersized vs expected bytes, or archive probe fail before extract           |
| `DOWNLOAD_EXTRACT_FAILED`              | Archive extraction failed                        |
| `DOWNLOAD_EXTRACT_UNSUPPORTED_FORMAT`  | Unsupported archive format (layout or probe)     |
| `DOWNLOAD_VALIDATION_FAILED`           | Extracted files failed validation                |
| `DOWNLOAD_FINALIZE_FAILED`             | Ready marker or manifest could not be written    |
| `DOWNLOAD_LEXICON_NOT_FOUND`           | The source publishes no lexicon with that file name |
| `DOWNLOAD_DISK_SPACE_INSUFFICIENT`     | Available disk is below required threshold       |
| `DOWNLOAD_CANCELLED`                   | Explicit cancellation/abort                      |
| `DOWNLOAD_PAUSED`                      | Explicit pause state; the `PauseError` of a paused download or extraction carries it as `error.code` |
| `DOWNLOAD_INVALID_LAYOUT`              | Source returned invalid layout/assets contract   |
| `DOWNLOAD_CANCEL_FAILED` | Cancelling a foreground download failed. |
| `DOWNLOAD_CHECKSUM_FAILED` | The checksum of a downloaded file could not be computed. |
| `DOWNLOAD_CHECKSUM_MISMATCH` | The checksum of a downloaded file differs from the expected one. |
| `DOWNLOAD_ASSETS_INCOMPLETE` | Some files of the model failed to download; the retry downloads only those. |
| `DOWNLOAD_FILES_MISSING` | Model files, an archive needed for extraction or the QNN storage directory could not be found. |
| `DOWNLOAD_INTERNAL_ERROR` | An unexpected native failure of the download or extraction. |
| `DOWNLOAD_INVALID_ARGUMENT` | The download needs an id, a URL and a destination; a model id that is not one folder name, or an asset path that is absolute, has a `..` segment or contains a NUL character, is refused. |
| `DOWNLOAD_INVALID_URL` | The download URL is not valid. |
| `DOWNLOAD_PAUSE_FAILED` | Pausing a foreground download failed. |
| `DOWNLOAD_QNN_STORAGE_RENAME_FAILED` | A native QNN migration rename failed. The migration logs the filesystem error and preserves the legacy entry. |
| `DOWNLOAD_RESUME_FAILED` | Resuming a foreground download failed. |
| `DOWNLOAD_START_FAILED` | The foreground download could not be started. |

When handling failures, branch on `isPauseError(error)` / `isPauseCompatibleError(error)` first, then `isDownloadError(error)` and `error.code`.

## Troubleshooting

| Symptom                               | Likely Cause                                         | Action                                                               |
| ------------------------------------- | ---------------------------------------------------- | -------------------------------------------------------------------- |
| `Unknown model id`                    | Registry cache for selected source is stale or empty | Call `refreshModels(category, { source, forceRefresh: true })` first |
| `DOWNLOAD_SOURCE_AUTH_FAILED`         | Missing/invalid token or headers                     | Use `configureSource(sourceId, { token, headers })`                  |
| `DOWNLOAD_EXTRACT_UNSUPPORTED_FORMAT` | Provider returned unsupported archive layout         | Return one of supported formats only                                 |
| `DOWNLOAD_INVALID_LAYOUT`             | Provider returned inconsistent `layout`/`assets`     | Validate provider output before returning models                     |
| Truncated archive / probe / checksum  | Incomplete transfer or bad archive                   | The download is listed as `phase: 'failed'`; `resumeDownload(...)` retries it, or `deleteIncompleteDownload(...)`; see [extraction probe](extraction.md#probearchiveintegrityfilepath-options) |
| Empty model list                      | Fetch failed and no valid cache present              | Check network/source endpoint and retry refresh                      |

## Use case examples

<details>
<summary>Warm up mandatory models during app bootstrap</summary>

```ts
import {
  BUILTIN_SOURCE_IDS,
  ModelCategory,
  ensureModel,
  refreshModels,
} from 'react-native-sherpa-onnx/download';

const source = BUILTIN_SOURCE_IDS.GITHUB_K2_FSA;

await refreshModels(ModelCategory.Stt, { source, forceRefresh: true });

const stt = await ensureModel(ModelCategory.Stt, 'sherpa-onnx-whisper-tiny', {
  source,
  onProgress: (p) => console.log('[stt]', p.phase, p.percent),
});

const vad = await ensureModel(ModelCategory.Vad, 'silero_vad', {
  source,
  onProgress: (p) => console.log('[vad]', p.phase, p.percent),
});

console.log(stt.localPath, vad.localPath);
```

</details>

<details>
<summary>Pause and resume long download from background-safe UI controls</summary>

```ts
import {
  BUILTIN_SOURCE_IDS,
  ModelCategory,
  downloadModel,
  isPauseError,
  pauseDownload,
  resumeDownload,
} from 'react-native-sherpa-onnx/download';

const source = BUILTIN_SOURCE_IDS.HUGGINGFACE;

const run = downloadModel(ModelCategory.Tts, 'vits-piper-en_US-lessac-medium', {
  source,
});

await pauseDownload(
  ModelCategory.Tts,
  'vits-piper-en_US-lessac-medium',
  source
);

try {
  await run;
} catch (error) {
  if (!isPauseError(error)) {
    throw error;
  }
}

const done = await resumeDownload(
  ModelCategory.Tts,
  'vits-piper-en_US-lessac-medium',
  { source }
);

console.log(done.localPath);
```

</details>

<details>
<summary>Two custom sources (example.com/stt + example.com/tts) with mixed assets and Basic Auth</summary>

```ts
import {
  ModelCategory,
  configureSource,
  ensureModel,
  refreshModels,
  registerSource,
  sourceFetch,
  type SourceFetchContext,
  type SourceModel,
  type SourceProvider,
} from 'react-native-sherpa-onnx/download';

type RemoteModel = {
  id: string;
  displayName: string;
  type: 'archive' | 'mixed-folder';
  archiveUrl?: string;
  rootOnnxUrl?: string;
  tokensUrl?: string;
  legacyArchiveUrl?: string;
  bytes?: number;
};

async function listExampleModels(
  endpoint: string,
  category: ModelCategory,
  ctx: SourceFetchContext
): Promise<SourceModel[]> {
  const { response } = await sourceFetch(endpoint, ctx, {
    headers: {
      Accept: 'application/json',
    },
  });

  const body = (await response.json()) as { models: RemoteModel[] };

  return body.models.map((model) => {
    if (model.type === 'archive') {
      return {
        id: model.id,
        displayName: model.displayName,
        category,
        layout: {
          kind: 'archive',
          format: 'tar.bz2',
          extract: true,
        },
        assets: [
          {
            relativePath: `${model.id}.tar.bz2`,
            url: model.archiveUrl ?? `${endpoint}/${model.id}.tar.bz2`,
            bytes: model.bytes,
          },
        ],
        bytes: model.bytes ?? 0,
      };
    }

    return {
      id: model.id,
      displayName: model.displayName,
      category,
      layout: {
        kind: 'folder',
        format: 'none',
        extract: false,
      },
      assets: [
        {
          // Root file in model directory
          relativePath: 'model.onnx',
          url: model.rootOnnxUrl ?? `${endpoint}/${model.id}/model.onnx`,
        },
        {
          // Regular nested asset
          relativePath: 'config/tokens.txt',
          url: model.tokensUrl ?? `${endpoint}/${model.id}/config/tokens.txt`,
        },
        {
          // Archive file inside folder-layout model (stored as file, not auto-extracted)
          relativePath: 'legacy/old-weights.tar.gz',
          url:
            model.legacyArchiveUrl ??
            `${endpoint}/${model.id}/legacy/old-weights.tar.gz`,
        },
      ],
      bytes: model.bytes ?? 0,
    };
  });
}

const sttSource: SourceProvider = {
  id: 'example_stt',
  label: 'Example STT Source',
  supportsCategory: (category) => category === ModelCategory.Stt,
  listModels: (_category, ctx) =>
    listExampleModels('https://example.com/stt/models', ModelCategory.Stt, ctx),
};

const ttsSource: SourceProvider = {
  id: 'example_tts',
  label: 'Example TTS Source',
  supportsCategory: (category) => category === ModelCategory.Tts,
  listModels: (_category, ctx) =>
    listExampleModels('https://example.com/tts/models', ModelCategory.Tts, ctx),
};

registerSource(sttSource);
registerSource(ttsSource);

// user:password must be Base64-encoded (for example: "myuser:mypass" -> "bXl1c2VyOm15cGFzcw==")
const basicToken = 'bXl1c2VyOm15cGFzcw==';

configureSource('example_stt', {
  token: basicToken,
  tokenScheme: 'Basic',
  headers: {
    'X-Client': 'sherpa-mobile',
  },
});

configureSource('example_tts', {
  token: basicToken,
  tokenScheme: 'Basic',
  headers: {
    'X-Client': 'sherpa-mobile',
  },
});

await refreshModels(ModelCategory.Stt, {
  source: 'example_stt',
  forceRefresh: true,
});

await refreshModels(ModelCategory.Tts, {
  source: 'example_tts',
  forceRefresh: true,
});

const sttReady = await ensureModel(ModelCategory.Stt, 'stt-mixed-assets-v1', {
  source: 'example_stt',
});

const ttsReady = await ensureModel(ModelCategory.Tts, 'tts-voice-en-v1', {
  source: 'example_tts',
});

console.log(sttReady.localPath, ttsReady.localPath);
```

</details>

## Example app


| ![Download manager: category and model id, progress bars, Start and pause buttons](./images/example/download_1.png) | ![Download manager: downloaded models listed by category with a Delete button](./images/example/download_2.png) | ![Download manager: category picker listing TTS, STT, VAD and other categories](./images/example/download_3.png) |
| --- | --- | --- |

*Screenshots: the example app's Download manager screen — left: the download target (category and model id) with the download and extraction progress and pause buttons; middle: the downloaded models grouped by category, with a Delete button on the ready model; right: the category picker sheet.*


The monorepo example exposes **Download manager** as a developer showcase for this API. See [example/README.md](../example/README.md#download-manager-showcase).

---

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) - Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
