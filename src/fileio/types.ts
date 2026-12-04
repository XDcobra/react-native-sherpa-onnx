/**
 * File I/O types for react-native-sherpa-onnx/fileio.
 *
 * Unified, type-safe location model for file sources and destinations
 * across Android (SAF, PAD) and iOS (local paths, security-scoped URLs).
 */

// ========== Location Types ==========

/**
 * Well-known app-relative base directories.
 * The native resolver maps these to platform-specific absolute paths.
 */
export type AppBaseDir =
  | 'cache'
  | 'documents'
  | 'files'
  | 'tmp'
  | 'externalFiles'
  /**
   * Android APK bundled assets (`android/app/src/main/assets/...`).
   * Distinct from sandboxed `files`. The APK zip entry is **not** a seekable
   * file: native copies it into app cache (`<cache>/fileio_apkasset/…`) on first
   * open, then reuses that file. Choose `apkAsset` knowing that extra disk and
   * a one-time copy happen; prefer `fs` / `app:cache` if you already materialized
   * the file. iOS: unsupported (`FILEIO_UNSUPPORTED_ON_PLATFORM`).
   */
  | 'apkAsset'
  /**
   * iOS main bundle resources (e.g. Copy Bundle Resources in Xcode).
   * Android: unsupported (`FILEIO_UNSUPPORTED_ON_PLATFORM`).
   */
  | 'appBundle';

/**
 * One location to try when resolving {@link FileSource} `kind: 'auto'`.
 *
 * - `'fs'` — treat `path` as an absolute filesystem directory path
 * - `AppBaseDir` — `{ kind: 'app', base, path }` with the same relative `path`
 * - `{ pad: packName }` — `{ kind: 'pad', packName, path }`
 */
export type FileSourceAutoTryTarget = 'fs' | AppBaseDir | { pad: string };

/**
 * Discriminated union describing where to read a file from.
 * Native resolvers map each kind to platform-appropriate I/O.
 *
 * Use `kind: 'auto'` only for model detect/init resolution (see `resolveFileSourceForDetect`).
 * It is not supported by `copyFile` / `shareFile` — resolve to a concrete source first.
 */
export type FileSource =
  | { kind: 'fs'; path: string }
  | { kind: 'app'; base: AppBaseDir; path: string }
  | {
      kind: 'contentUri';
      uri: string;
      /** Optional file name hint for demuxer selection (extension). */ displayName?: string;
    }
  | { kind: 'securityScoped'; uri: string; displayName?: string }
  | { kind: 'pad'; packName: string; path: string }
  | {
      kind: 'auto';
      /** Relative (app/pad/bundled) or absolute (`fs`) path to probe at each try target. */
      path: string;
      /** Non-empty ordered list of locations to try; first existing directory wins. */
      tryOrder: FileSourceAutoTryTarget[];
    };

/**
 * Discriminated union describing where to write a file to.
 * Platform-incompatible kinds fail with FILEIO_UNSUPPORTED_ON_PLATFORM.
 */
export type FileDestination =
  | { kind: 'fs'; path: string }
  | { kind: 'app'; base: AppBaseDir; path: string }
  | { kind: 'contentUri'; uri: string }
  | {
      kind: 'contentTree';
      treeUri: string;
      filename: string;
      /** Required. MIME type for the created SAF document. */
      mimeType: string;
    }
  | { kind: 'securityScoped'; uri: string };

/**
 * Canonical reference to a file after a write/copy operation.
 * Always contains the concrete location the file was written to.
 */
export type ResolvedFileRef =
  | { kind: 'fs'; path: string }
  | { kind: 'contentUri'; uri: string };

// ========== Options ==========

/**
 * Progress event emitted during file I/O operations (copy, conversion).
 */
export interface FileIOProgressEvent {
  /** Bytes transferred so far. */
  bytesTransferred: number;
  /** Total bytes (0 if unknown, e.g. content:// streams without Content-Length). */
  totalBytes: number;
  /** Progress percentage 0–100 (0 when totalBytes is unknown). */
  percent: number;
}

export interface CopyFileOptions {
  /**
   * Overwrite existing file at destination.
   * @default true
   */
  overwrite?: boolean;
  /** Create parent directories if they don't exist (fs/app destinations only). */
  createParentDirectories?: boolean;
  /** AbortSignal to cancel the copy. */
  signal?: AbortSignal;
  /** Progress callback. */
  onProgress?: (event: FileIOProgressEvent) => void;
}

export interface CopyFileResult {
  /** Number of bytes written. */
  bytesCopied: number;
  /** Canonical reference to the output file. */
  output: ResolvedFileRef;
}

export interface ReadTextOptions {
  /**
   * Text encoding.
   * @default 'utf8'
   */
  encoding?: 'utf8';
}

export interface SaveTextOptions {
  /**
   * Text encoding.
   * @default 'utf8'
   */
  encoding?: 'utf8';
  /**
   * Overwrite existing file at destination.
   * @default true
   */
  overwrite?: boolean;
}

export interface ShareFileOptions {
  /**
   * MIME type for the share intent. Inferred if omitted (Android: from the content
   * resolver; several files of different types share as their common top-level type, e.g. `audio/*`).
   * iOS: ignored, the type comes from the file name.
   */
  mimeType?: string;
  /** Android: chooser title. iOS: ignored. */
  title?: string;
  /**
   * iPad and Mac: the rectangle the share popover points at, in window coordinates
   * (points), e.g. from `measureInWindow` on the button that opened it. Default: the
   * centre of the window, without an arrow. Ignored where the sheet is not a popover.
   */
  anchor?: ShareAnchor;
}

export interface ShareAnchor {
  x: number;
  y: number;
  width: number;
  height: number;
}

export interface ShareResult {
  /**
   * iOS: `true` when the user finished sharing to a target, `false` when the sheet was
   * dismissed or the target was cancelled. Android: `null`; the chooser does not report it.
   */
  completed: boolean | null;
  /** iOS: the activity type of the chosen target (e.g. `com.apple.UIKit.activity.Mail`); otherwise `null`. */
  activityType: string | null;
}

/**
 * LRU + age policy for stream-only FileSources copied into `<cache>/fileio_nofd/`.
 * Does not apply to `apkAsset`. Omitted fields keep the current native value.
 */
export interface NoFdCacheOptions {
  /**
   * Hard size cap in bytes. Evicts unpinned files, oldest access first.
   * Must be an integer `> 0`.
   * @default 536870912 (512 MiB)
   */
  maxBytes?: number;
  /**
   * Max age in milliseconds since last open/copy. `0` deletes as soon as
   * unpinned. Must be an integer `>= 0`.
   * @default 86400000 (24 h)
   */
  maxAgeMs?: number;
}

export interface ConfigureFileIOOptions {
  noFdCache?: NoFdCacheOptions;
}

// ========== Error Codes ==========

export const FileIOErrorCode = {
  /** Argument validation failed (invalid kind, missing required field, etc.) */
  INVALID_ARGUMENT: 'FILEIO_INVALID_ARGUMENT',
  /** The location kind is not recognized. */
  UNSUPPORTED_LOCATION_KIND: 'FILEIO_UNSUPPORTED_LOCATION_KIND',
  /** The location kind is valid but not supported on this platform. */
  UNSUPPORTED_ON_PLATFORM: 'FILEIO_UNSUPPORTED_ON_PLATFORM',
  /** Missing or expired SAF/security-scoped permission. */
  PERMISSION_DENIED: 'FILEIO_PERMISSION_DENIED',
  /** Source file/URI not found. */
  NOT_FOUND: 'FILEIO_NOT_FOUND',
  /** Destination already exists and overwrite is false. */
  ALREADY_EXISTS: 'FILEIO_ALREADY_EXISTS',
  /** Error reading from source. */
  READ_FAILED: 'FILEIO_READ_FAILED',
  /** Error writing to destination. */
  WRITE_FAILED: 'FILEIO_WRITE_FAILED',
  /** Failed to resolve source or destination to a native handle. */
  RESOLVE_FAILED: 'FILEIO_RESOLVE_FAILED',
  /** Operation was cancelled via AbortSignal / cancelFileIO. */
  CANCELLED: 'FILEIO_CANCELLED',
  /** The app base dir path traversal was blocked by the security whitelist. */
  PATH_TRAVERSAL_BLOCKED: 'FILEIO_PATH_TRAVERSAL_BLOCKED',
} as const;

export type FileIOErrorCodeValue =
  (typeof FileIOErrorCode)[keyof typeof FileIOErrorCode];
