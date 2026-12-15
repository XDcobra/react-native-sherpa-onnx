import { sdkError } from '../sdkError';
import { NativeEventEmitter, NativeModules } from 'react-native';
import SherpaOnnx from '../NativeSherpaOnnx';
import type {
  FileSource,
  FileDestination,
  CopyFileOptions,
  CopyFileResult,
  ResolvedFileRef,
  ReadTextOptions,
  SaveTextOptions,
  ShareFileOptions,
  ShareResult,
  FileIOProgressEvent,
  ConfigureFileIOOptions,
} from './types';
import { FileIOErrorCode } from './types';
import {
  assertFileDestinationSupportedOnPlatform,
  assertFileLocationsSupportedOnPlatform,
  assertFileSourceSupportedOnPlatform,
  createFileIOError,
} from './platformValidation';

// Re-export all types
export type {
  FileSource,
  FileSourceAutoTryTarget,
  FileDestination,
  AppBaseDir,
  ResolvedFileRef,
  CopyFileOptions,
  CopyFileResult,
  ReadTextOptions,
  SaveTextOptions,
  ShareFileOptions,
  ShareAnchor,
  ShareResult,
  FileIOProgressEvent,
  FileIOErrorCodeValue,
  NoFdCacheOptions,
  ConfigureFileIOOptions,
} from './types';

export { FileIOErrorCode } from './types';
export {
  isFileSource,
  isConcreteFileSource,
  isValidFileSource,
} from './isFileSource';
export {
  assertFileDestinationSupportedOnPlatform,
  assertFileLocationsSupportedOnPlatform,
  assertFileSourceSupportedOnPlatform,
  createFileIOError,
} from './platformValidation';

let eventEmitter: NativeEventEmitter | null = null;
function getEventEmitter(): NativeEventEmitter {
  if (!eventEmitter) {
    eventEmitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
  }
  return eventEmitter;
}

let idCounter = 0;
function generateOperationId(): string {
  return `fio_${Date.now()}_${++idCounter}`;
}

function parseResolvedFileRef(result: {
  outputKind: string;
  outputPath: string;
}): ResolvedFileRef {
  if (result.outputKind === 'contentUri') {
    return { kind: 'contentUri', uri: result.outputPath };
  }
  return { kind: 'fs', path: result.outputPath };
}

/**
 * Copy a file from source to destination.
 *
 * All source/destination resolution, streaming, and error handling happens natively.
 * A single TurboModule call — no intermediate JS bridge hops.
 *
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — `kind: 'auto'` or a malformed location.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source or destination kind is not valid on this OS.
 * @throws {Error} `FILEIO_CANCELLED` — `signal` aborted before or during the copy.
 * @throws {Error} `FILEIO_NOT_FOUND` — source path or URI does not exist.
 * @throws {Error} `FILEIO_PERMISSION_DENIED` — missing SAF / security-scoped permission.
 * @throws {Error} `FILEIO_ALREADY_EXISTS` — destination exists and `overwrite` is false.
 * @throws {Error} `FILEIO_READ_FAILED` — native read from the source failed.
 * @throws {Error} `FILEIO_WRITE_FAILED` — native write to the destination failed.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source or destination could not be opened.
 * @throws {Error} `FILEIO_PATH_TRAVERSAL_BLOCKED` — `app` path escaped the base dir whitelist.
 */
export async function copyFile(
  input: FileSource,
  output: FileDestination,
  options?: CopyFileOptions
): Promise<CopyFileResult> {
  if (input.kind === 'auto') {
    throw sdkError(
      FileIOErrorCode.INVALID_ARGUMENT,
      "FileSource kind 'auto' is for model path resolution only. Pass a concrete source to copyFile."
    );
  }
  assertFileLocationsSupportedOnPlatform(input, output);

  const operationId = generateOperationId();
  const overwrite = options?.overwrite ?? true;
  const createParentDirectories = options?.createParentDirectories ?? false;

  let progressSubscription: { remove: () => void } | null = null;
  let abortHandler: (() => void) | null = null;

  try {
    // Set up progress listener
    if (options?.onProgress) {
      const emitter = getEventEmitter();
      const onProgress = options.onProgress;
      progressSubscription = emitter.addListener('fileIOProgress', ((
        event: FileIOProgressEvent & { operationId: string }
      ) => {
        if (event.operationId === operationId) {
          onProgress({
            bytesTransferred: event.bytesTransferred,
            totalBytes: event.totalBytes,
            percent: event.percent,
          });
        }
      }) as any);
    }

    // Set up AbortSignal
    if (options?.signal) {
      if (options.signal.aborted) {
        throw sdkError('FILEIO_CANCELLED', 'Operation cancelled');
      }
      abortHandler = () => {
        SherpaOnnx.cancelFileIO(operationId);
      };
      options.signal.addEventListener('abort', abortHandler);
    }

    const result = await SherpaOnnx.copyFile(
      input as any,
      output as any,
      overwrite,
      createParentDirectories,
      operationId
    );

    return {
      bytesCopied: result.bytesCopied,
      output: parseResolvedFileRef(result),
    };
  } finally {
    progressSubscription?.remove();
    if (abortHandler && options?.signal) {
      options.signal.removeEventListener('abort', abortHandler);
    }
  }
}

/**
 * Read a whole file as text.
 *
 * Reading and decoding happen natively; the text reaches JS as one string, without
 * the base64 and `Buffer` round trip that makes large files slow on the JS thread.
 * A leading UTF-8 byte order mark is removed.
 *
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — `kind: 'auto'` or a malformed source.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source kind is not valid on this OS.
 * @throws {Error} `FILEIO_NOT_FOUND` — source path or URI does not exist.
 * @throws {Error} `FILEIO_PERMISSION_DENIED` — missing SAF / security-scoped permission.
 * @throws {Error} `FILEIO_READ_FAILED` — the file could not be read or is not valid UTF-8.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source could not be opened.
 */
export async function readText(
  input: FileSource,
  options?: ReadTextOptions
): Promise<string> {
  if (input.kind === 'auto') {
    throw createFileIOError(
      FileIOErrorCode.INVALID_ARGUMENT,
      "FileSource kind 'auto' is for model path resolution only. Pass a concrete source to readText."
    );
  }
  assertFileSourceSupportedOnPlatform(input);
  return SherpaOnnx.readText(input as any, options?.encoding ?? 'utf8');
}

/**
 * Write a string to a file destination.
 *
 * For contentTree destinations, the mimeType from the destination is used
 * for SAF document creation.
 *
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — malformed destination.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — destination kind is not valid on this OS.
 * @throws {Error} `FILEIO_PERMISSION_DENIED` — missing SAF / security-scoped permission.
 * @throws {Error} `FILEIO_ALREADY_EXISTS` — destination exists and `overwrite` is false.
 * @throws {Error} `FILEIO_WRITE_FAILED` — native write failed.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — destination could not be opened.
 * @throws {Error} `FILEIO_PATH_TRAVERSAL_BLOCKED` — `app` path escaped the base dir whitelist.
 */
export async function saveText(
  text: string,
  output: FileDestination,
  options?: SaveTextOptions
): Promise<ResolvedFileRef> {
  const encoding = options?.encoding ?? 'utf8';
  const overwrite = options?.overwrite ?? true;

  assertFileDestinationSupportedOnPlatform(output);

  const result = await SherpaOnnx.saveText(
    text,
    output as any,
    encoding,
    overwrite
  );

  return parseResolvedFileRef(result);
}

/**
 * Open the system share sheet for a file.
 *
 * Side-effect only — returns void.
 *
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — `kind: 'auto'` or a malformed source.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source kind is not valid on this OS.
 * @throws {Error} `FILEIO_NOT_FOUND` — source path or URI does not exist.
 * @throws {Error} `FILEIO_PERMISSION_DENIED` — missing SAF / security-scoped permission.
 * @throws {Error} `FILEIO_READ_FAILED` — native could not open the file for sharing.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source could not be opened.
 */
function assertShareable(input: FileSource): void {
  if (input.kind === 'auto') {
    throw sdkError(
      FileIOErrorCode.INVALID_ARGUMENT,
      "FileSource kind 'auto' is for model path resolution only. Pass a concrete source to shareFile."
    );
  }
  assertFileSourceSupportedOnPlatform(input);
}

function toShareResult(raw: unknown): ShareResult {
  const r = (raw ?? {}) as { completed?: unknown; activityType?: unknown };
  return {
    completed: typeof r.completed === 'boolean' ? r.completed : null,
    activityType:
      typeof r.activityType === 'string' && r.activityType.length > 0
        ? r.activityType
        : null,
  };
}

/**
 * Open the system share sheet for one file. Same as {@link shareFiles} with one source.
 */
export async function shareFile(
  input: FileSource,
  options?: ShareFileOptions
): Promise<ShareResult> {
  return shareFiles([input], options);
}

/**
 * Open the system share sheet for one or more files at once.
 *
 * - iOS: resolves when the sheet is closed. Temporary copies made for the share
 *   (stream sources) stay until then. On iPad the sheet is a popover at
 *   `options.anchor` (default: the window centre).
 * - Android: resolves once the chooser is shown (`completed: null`); the receiving
 *   app reads the files later, so keep them until the user is back in your app.
 *
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — no sources, an `auto` source, or an invalid anchor.
 */
export async function shareFiles(
  inputs: ReadonlyArray<FileSource>,
  options?: ShareFileOptions
): Promise<ShareResult> {
  if (inputs.length === 0) {
    throw createFileIOError(
      FileIOErrorCode.INVALID_ARGUMENT,
      'shareFiles needs at least one source'
    );
  }
  inputs.forEach(assertShareable);
  const anchor = options?.anchor;
  if (
    anchor != null &&
    ![anchor.x, anchor.y, anchor.width, anchor.height].every((v) =>
      Number.isFinite(v)
    )
  ) {
    throw createFileIOError(
      FileIOErrorCode.INVALID_ARGUMENT,
      'anchor needs finite x, y, width and height'
    );
  }
  const raw = await SherpaOnnx.shareFiles(inputs as any, {
    mimeType: options?.mimeType ?? '',
    title: options?.title ?? '',
    ...(anchor ? { anchor } : {}),
  });
  return toShareResult(raw);
}

function assertNonNegInt(name: string, value: number, min: number): void {
  if (!Number.isInteger(value) || value < min) {
    throw createFileIOError(
      FileIOErrorCode.INVALID_ARGUMENT,
      `${name} must be an integer >= ${min}`
    );
  }
}

/**
 * Configure the stream-only demux cache (`fileio_nofd`).
 * Default: 512 MiB LRU and 24 h max age. Unpinned files only; `apkAsset` is unchanged.
 *
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — `noFdCache` is not an object, or `maxBytes` / `maxAgeMs` is out of range.
 */
export async function configureFileIO(
  options?: ConfigureFileIOOptions
): Promise<void> {
  const cache = options?.noFdCache;
  if (cache != null) {
    if (typeof cache !== 'object' || Array.isArray(cache)) {
      throw createFileIOError(
        FileIOErrorCode.INVALID_ARGUMENT,
        'noFdCache must be an object'
      );
    }
    if (cache.maxBytes !== undefined) {
      if (!Number.isInteger(cache.maxBytes) || cache.maxBytes <= 0) {
        throw createFileIOError(
          FileIOErrorCode.INVALID_ARGUMENT,
          'noFdCache.maxBytes must be an integer > 0'
        );
      }
    }
    if (cache.maxAgeMs !== undefined) {
      assertNonNegInt('noFdCache.maxAgeMs', cache.maxAgeMs, 0);
    }
  }
  await SherpaOnnx.configureFileIO((options ?? {}) as Object);
}
