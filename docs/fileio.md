# File I/O (`react-native-sherpa-onnx/fileio`)

## Introduction

Generic file operations using **`FileSource`** and **`FileDestination`** descriptors. Supports filesystem paths, app directories, Android `content://` URIs, Android SAF directory trees, iOS security-scoped URLs, and Android Play Asset Delivery (`pad`) sources.

**PAD / ODR delivery** (install-time or fetch) is **not** part of fileio — see [model-delivery-pad-odr.md](./model-delivery-pad-odr.md).

**Import path:** `react-native-sherpa-onnx/fileio`

## Concepts

Instead of method-per-platform helpers (`copyContentUriToCache`, `copyFileToContentUri`, etc.), all file operations use a unified **source → destination** pattern with discriminated union descriptors:

```ts
type FileSource =
  | { kind: 'fs'; path: string }
  | { kind: 'app'; base: AppBaseDir; path: string }
  | { kind: 'contentUri'; uri: string }
  | { kind: 'securityScoped'; uri: string }
  | { kind: 'pad'; packName: string; path: string };

type FileDestination =
  | { kind: 'fs'; path: string }
  | { kind: 'app'; base: AppBaseDir; path: string }
  | { kind: 'contentUri'; uri: string }
  | { kind: 'contentTree'; treeUri: string; filename: string; mimeType: string }
  | { kind: 'securityScoped'; uri: string };

type AppBaseDir = 'cache' | 'documents' | 'files' | 'tmp' | 'externalFiles' | 'apkAsset' | 'appBundle';
```

## Platform notes

| Kind | Android | iOS |
|------|---------|-----|
| `fs` | Absolute path | Absolute path |
| `app` | `cache`/`documents`/`files`/`tmp`/`externalFiles`; Android: `apkAsset` (APK zip entry — native copies to `<cache>/fileio_apkasset/` on first open, then reuses that file); iOS: `appBundle` | `cache`/`documents`/`files`/`tmp` (`externalFiles` unsupported) |
| `contentUri` with ParcelFileDescriptor | Opened via `/proc/self/fd/N` (seekable) | Rejects |
| `contentUri` stream (no PFD) | Resolver yields a stream. **Video demux** copies to `<cache>/fileio_nofd/<sha256>` (cache hit on reuse; unpinned copies follow the [fileio_nofd policy](#configurefileiooptions), default 512 MiB / 24 h). **Image** reads the stream in memory. **PDF/document** reject (`ERR_*_OPEN_FAILED`). **Audio decode** uses a temp file deleted after decode. | Rejects |
| `contentTree` | SAF tree URI (creates document) | Rejects |
| `securityScoped` | Rejects | Security-scoped bookmark URL |
| `pad` | Installed PAD pack path (Android) | Rejects — use [model-delivery-pad-odr.md](./model-delivery-pad-odr.md) on iOS |

`apkAsset` is not a real file inside the APK. Choosing it means a cache copy (then cache hit) for every `FileSource` consumer. Prefer `fs` / `app:cache` if you already materialized the file.

FFmpeg demux (`createOfflineVideoBufferFromFile`, `ingestFileToLiveVideoBuffer`) also needs a seekable file. An Android `contentUri` without a ParcelFileDescriptor is copied to `<cache>/fileio_nofd/` on first open; the same URI is a cache hit later. PDF/document still reject a stream-only source.

`fileio_nofd` is a demux scratch cache, not user storage. Default policy: **512 MiB LRU** and **24 h** max age, **unpinned files only** (an open offline VideoBuffer keeps its copy). Deleting a cache file does not delete the original URI; the next still-valid open recopies. Override with [`configureFileIO`](#configurefileiooptions). `apkAsset` is separate and is not evicted by this policy.

## Quick start

```ts
import { copyFile, saveText, shareFile, configureFileIO } from 'react-native-sherpa-onnx/fileio';
import type { FileSource, FileDestination } from 'react-native-sherpa-onnx/fileio';

// Copy a user-picked content URI to app cache
const result = await copyFile(
  { kind: 'contentUri', uri: pickedUri },
  { kind: 'app', base: 'cache', path: 'reference.wav' }
);
if (result.output.kind === 'fs') {
  console.log(result.output.path); // absolute cache path
}

// Copy local file to SAF tree
await copyFile(
  { kind: 'fs', path: '/data/.../out.mp3' },
  { kind: 'contentTree', treeUri: dirUri, filename: 'out.mp3', mimeType: 'audio/mpeg' }
);

// Share a file
await shareFile({ kind: 'fs', path: '/path/to/out.wav' }, { mimeType: 'audio/wav' });

// Save text to SAF tree
await saveText('Hello', {
  kind: 'contentTree',
  treeUri: dirUri,
  filename: 'note.txt',
  mimeType: 'text/plain',
});

// Optional: tighter stream-copy cache (default 512 MiB / 24 h)
await configureFileIO({
  noFdCache: { maxBytes: 256 * 1024 * 1024, maxAgeMs: 60 * 60 * 1000 },
});
```

## Progress & cancellation

`copyFile` supports progress callbacks and `AbortSignal` cancellation:

```ts
const controller = new AbortController();

const result = await copyFile(
  { kind: 'fs', path: largePath },
  { kind: 'contentTree', treeUri: dirUri, filename: 'big.wav', mimeType: 'audio/wav' },
  {
    signal: controller.signal,
    onProgress: (event) => {
      console.log(`${event.percent}% (${event.bytesTransferred}/${event.totalBytes})`);
    },
  }
);

// To cancel: controller.abort();
```

## API reference

### `copyFile(source, destination, options?)`

```ts
function copyFile(
  source: FileSource,
  destination: FileDestination,
  options?: CopyFileOptions
): Promise<CopyFileResult>;
```

Copy bytes from source to destination. Returns `{ bytesCopied, output }`.

**Options:**

- `signal?: AbortSignal` — cancel the operation
- `onProgress?: (event: FileIOProgressEvent) => void` — progress updates

### `readText(source, options?)`

```ts
function readText(
  source: FileSource,
  options?: ReadTextOptions
): Promise<string>;
```

```ts
const json = await readText({ kind: 'fs', path: `${dir}/index.json` });
```

Read a whole file as UTF-8 text. Reading and decoding happen natively, so large files reach JS as one string without a base64 and `Buffer` round trip on the JS thread. A leading byte order mark is removed. Rejects with `FILEIO_NOT_FOUND` when the file does not exist and `FILEIO_READ_FAILED` when it cannot be read or is not valid UTF-8. `kind: 'auto'` is not accepted.

**Options:**

- `encoding?: 'utf8'` — text encoding (default: `utf8`)

### `saveText(text, destination, options?)`

```ts
function saveText(
  text: string,
  destination: FileDestination,
  options?: SaveTextOptions
): Promise<ResolvedFileRef>;
```

Write UTF-8 text to the destination. Returns a `ResolvedFileRef`.

**Options:**

- `encoding?: 'utf8'` — text encoding (default: `utf8`)
- `overwrite?: boolean` — overwrite destination if it already exists (default: `true`)

### `shareFile(source, options?)` / `shareFiles(sources, options?)`

```ts
function shareFile(
  source: FileSource,
  options?: ShareFileOptions
): Promise<ShareResult>;

function shareFiles(
  sources: ReadonlyArray<FileSource>,
  options?: ShareFileOptions
): Promise<ShareResult>;
```

Open the system share sheet for one file or for several files at once.

- **iOS:** resolves when the sheet is closed. Files stay readable until then (temporary copies and security-scoped access are released afterwards). On iPad the sheet is a popover that points at `options.anchor`; without an anchor it opens in the centre of the window.
- **Android:** resolves once the chooser is shown; `completed` is `null` because Android does not report what the user did. The receiving app reads the files later, so keep them until the user is back in your app.

**Options:**

- `mimeType?: string` — MIME type for the intent (Android). Omitted: the content type; several files of different types share as their common top-level type (e.g. `audio/*`).
- `title?: string` — chooser title (Android)
- `anchor?: { x, y, width, height }` — popover anchor in window coordinates (points), e.g. from `measureInWindow` on the button that opened the sheet (iPad)

**Result (`ShareResult`):**

- `completed: boolean | null` — iOS: `true` when the user finished sharing to a target, `false` when the sheet was dismissed; Android: `null`
- `activityType: string | null` — iOS: the chosen target's activity type

```ts
const { completed } = await shareFiles(
  [
    { kind: 'fs', path: audioPath },
    { kind: 'fs', path: notesPath },
  ],
  { anchor: { x, y, width, height } }
);
```

### `configureFileIO(options?)`

```ts
function configureFileIO(options?: ConfigureFileIOOptions): Promise<void>;
```

```ts
await configureFileIO({
  noFdCache: { maxBytes: 256 * 1024 * 1024, maxAgeMs: 0 },
});
```

Applies to `<cache>/fileio_nofd/` only. Omitted fields keep the current native value.

| `noFdCache` | Default | Meaning |
| --- | --- | --- |
| `maxBytes` | `536870912` (512 MiB) | Hard cap. Evicts **unpinned** files, oldest last-open first. Integer `> 0`. |
| `maxAgeMs` | `86400000` (24 h) | Max age since last open/copy. `0` = delete as soon as unpinned. Integer `>= 0`. |

A file is **pinned** while an offline VideoBuffer still has it open. Ingest pins only for the duration of the call. Eviction runs on process start, after each nofd copy/hit, after unpin, and when you call `configureFileIO`.

### `isFileSource(value)`

```ts
function isFileSource(value: unknown): value is FileSource;
```

```ts
import { isFileSource } from 'react-native-sherpa-onnx/fileio';
if (isFileSource(value) && value.kind === 'fs') console.log(value.path);
```

Check whether an untyped value is a non-null object with a string `kind`. This shallow guard leaves field, file, and platform validation to the operation that uses the source.

## Types and constants

```ts
import { copyFile, readText, saveText, shareFile, configureFileIO, FileIOErrorCode } from 'react-native-sherpa-onnx/fileio'; // runtime APIs + error code constants

import type {
  FileSource, // unified input source descriptor
  FileDestination, // unified output destination descriptor
  AppBaseDir, // app-relative base folders for kind='app'
  ResolvedFileRef, // resolved output reference returned by write operations
  CopyFileOptions, // copyFile options (progress, cancellation, overwrite, parent dirs)
  CopyFileResult, // bytesCopied + resolved output reference
  ReadTextOptions, // readText options (encoding)
  SaveTextOptions, // saveText options (encoding, overwrite)
  ShareFileOptions, // share sheet options
  FileIOProgressEvent, // copy progress payload
  FileIOErrorCodeValue, // string union of FILEIO_* codes
  NoFdCacheOptions, // fileio_nofd LRU / age
  ConfigureFileIOOptions, // configureFileIO payload
} from 'react-native-sherpa-onnx/fileio';
```

### `ResolvedFileRef`

Returned by write operations. Tells you where the file ended up:

```ts
type ResolvedFileRef =
  | { kind: 'fs'; path: string }
  | { kind: 'contentUri'; uri: string };
```

### `CopyFileResult`

```ts
interface CopyFileResult {
  bytesCopied: number;
  output: ResolvedFileRef;
}
```

### `FileIOProgressEvent`

```ts
interface FileIOProgressEvent {
  bytesTransferred: number;
  totalBytes: number;
  percent: number;
}
```

### Additional exported types

- `FileSourceAutoTryTarget` — One entry in the auto resolver's source search order.
- `ShareAnchor` — A rectangle used to anchor the iPad share popover.

## Error codes

Error codes thrown by file I/O operations:

| Code | Meaning |
|------|---------|
| `FILEIO_INVALID_ARGUMENT` | Argument validation failed |
| `FILEIO_UNSUPPORTED_LOCATION_KIND` | Unknown source/destination kind |
| `FILEIO_UNSUPPORTED_ON_PLATFORM` | Kind is valid but not supported on this platform |
| `FILEIO_PERMISSION_DENIED` | Missing permission for the operation |
| `FILEIO_NOT_FOUND` | Source file/URI does not exist |
| `FILEIO_ALREADY_EXISTS` | Destination exists and overwrite=false |
| `FILEIO_READ_FAILED` | Error while reading source |
| `FILEIO_WRITE_FAILED` | Error while writing destination |
| `FILEIO_RESOLVE_FAILED` | Resolver could not map source/destination |
| `FILEIO_CANCELLED` | Operation cancelled via AbortSignal (`name: 'AbortError'`) |
| `FILEIO_PATH_TRAVERSAL_BLOCKED` | App-relative path escaped base directory |

## Integration with other modules

`FileSource` and `FileDestination` are also accepted by:

- [`createOfflineAudioBufferFromFile(source)`](audiobuffer-offline.md) — decode audio from any source
- [`createOfflineImageBufferFromFiles(sources)`](imagebuffer-offline.md) — decode one or more images from `FileSource` / `FileSource[]`
- [`saveAudioAsFile(input, output, format, options?)`](audio-conversion.md) — save audio to any destination

## Related

- [Audio conversion](audio-conversion.md) (`react-native-sherpa-onnx/audio`)
- [Offline audio buffers](audiobuffer-offline.md) (`react-native-sherpa-onnx/audiobuffer`)
- [Offline image buffers](imagebuffer-offline.md) (`react-native-sherpa-onnx/imagebuffer`)

## Use case examples

<details>
<summary>Copy model archive from SAF picker into app documents directory</summary>

```ts
const copied = await copyFile(
  { kind: 'contentUri', uri: pickedArchiveUri },
  { kind: 'app', base: 'documents', path: 'models/whisper-tiny.tar.zst' },
  { createParentDirectories: true }
);

console.log(copied.bytesCopied, copied.output);
```

</details>

<details>
<summary>Cancel long copy operation with AbortController</summary>

```ts
const controller = new AbortController();
const promise = copyFile(
  { kind: 'fs', path: '/tmp/huge.wav' },
  { kind: 'contentTree', treeUri: exportTreeUri, filename: 'huge.wav', mimeType: 'audio/wav' },
  {
    signal: controller.signal,
    onProgress: (p) => console.log(p.percent),
  }
);

controller.abort();
await promise;
```

</details>

## Example app


| ![File I/O: FileDestination kind picker listing fs, app, contentUri and more](./images/example/fileio_1.png) | ![File I/O: audio source choice with LiveAudioBuffer selected, plus Copy button](./images/example/fileio_2.png) | ![File I/O: audio source choice with Asset Audio File selected](./images/example/fileio_3.png) |
| --- | --- | --- |

*Screenshots: the example app's File I/O screen — left: the FileDestination kind picker (fs, app, contentUri, contentTree, securityScoped); middle: the audio source choice with LiveAudioBuffer selected, above the Copy and Open document picker buttons; right: the same screen with Asset Audio File selected.*


The monorepo example exposes **File I/O** (`example/src/components/ExampleAudioSaveScreen.tsx` / File I/O showcase) as a developer showcase for this API. See [example/README.md](../example/README.md#file-io-showcase).

---

## Native crash diagnostics

If native code fails or the app crashes but the tombstone shows only a UI/GPU thread, inspect the SDK **last-activity ring buffer** (enabled by default when the native library loads). Full details: [native-diagnostics.md](./native-diagnostics.md) — Android log tag `SherpaNativeDiag`; iOS subsystem `com.sherpaonnx.diag`. Optional JS: `getNativeDiagnosticSnapshot` / `configureNativeDiagnostics` from `react-native-sherpa-onnx/diagnostics`.
