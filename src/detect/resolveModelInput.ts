/**
 * Map {@link FileSource} (from `fileio`) to native detect/init inputs (`modelDir` + `assetName`).
 *
 * This is not part of `fileio`: `fileio` handles copy/save/share and defines source *types*.
 * Model engines need a filesystem directory and/or a release-asset name for heuristics —
 * that mapping lives here and is shared by `detectModel`, `detectSttModel`, `createTts`, etc.
 *
 * Concrete kinds/bases map to exactly one strategy. `kind: 'auto'` tries an explicit
 * {@link FileSourceAutoTryTarget} list in order and uses the first resolvable directory.
 */
import { nativeErrorCode } from '../nativeBridge/nativeErrors';
import { exists } from '@dr.pogodin/react-native-fs';
import { Platform } from 'react-native';
import SherpaOnnx from '../NativeSherpaOnnx';
import { sdkError } from '../sdkError';
import {
  FileIOErrorCode,
  type FileSource,
  type FileSourceAutoTryTarget,
} from '../fileio/types';
import { resolveActualModelDir } from '../download/validation';
import { isFileSource } from '../fileio/isFileSource';

/** Resolved fields that every native detect method needs. */
export interface ResolvedDetectInput {
  /**
   * Absolute filesystem directory path for file-tree detection,
   * or `''` when no listable directory is available (name-only mode).
   */
  modelDir: string;
  /**
   * Release-asset stem / folder basename for name-based heuristics.
   * `null` when no usable name can be derived.
   */
  assetName: string | null;
}

type ConcreteFileSource = Exclude<FileSource, { kind: 'auto' }>;

function deriveAssetName(raw: string | undefined | null): string | null {
  if (!raw) return null;
  const trimmed = raw.trim();
  if (!trimmed) return null;
  const leaf = trimmed.split(/[\\/]/).filter(Boolean).pop();
  if (!leaf) return null;
  return leaf
    .replace(/\.tar\.bz2$/i, '')
    .replace(/\.tar\.gz$/i, '')
    .replace(/\.tgz$/i, '')
    .replace(/\.zip$/i, '')
    .replace(/\.onnx$/i, '')
    .replace(/\.ort$/i, '');
}

function isDirectModelFilePath(path: string): boolean {
  const lower = path.trim().toLowerCase();
  return lower.endsWith('.onnx') || lower.endsWith('.ort');
}

function getDirectoryOfPath(filePath: string): string {
  const normalized = filePath.trim().replace(/\\/g, '/');
  const lastSlash = normalized.lastIndexOf('/');
  if (lastSlash <= 0) {
    return normalized.startsWith('/') ? '/' : '.';
  }
  return normalized.slice(0, lastSlash);
}

function deriveAssetNameFromUri(uri: string): string | null {
  try {
    const pathPart = uri.split('?')[0]!.split('#')[0]!;
    const decoded = decodeURIComponent(pathPart);
    return deriveAssetName(decoded);
  } catch {
    return null;
  }
}

function createFileIOError(code: string, message: string): never {
  throw sdkError(code, message);
}

function platformOs(): string {
  return (Platform as { OS?: string } | undefined)?.OS ?? 'unknown';
}

function normalizeRelativePathForDetect(
  path: string,
  locationKind: 'app' | 'pad'
): string {
  const trimmed = path.trim();
  if (!trimmed) {
    return '';
  }

  const normalized = trimmed.replace(/\\/g, '/');

  if (normalized.startsWith('/') || /^[a-zA-Z]:\//.test(normalized)) {
    createFileIOError(
      FileIOErrorCode.PATH_TRAVERSAL_BLOCKED,
      `${locationKind} source path must be relative: ${path}`
    );
  }

  const segments = normalized.split('/');
  if (segments.some((segment) => segment === '..')) {
    createFileIOError(
      FileIOErrorCode.PATH_TRAVERSAL_BLOCKED,
      `Path traversal is not allowed in ${locationKind} source path: ${path}`
    );
  }

  return segments
    .filter((segment) => segment.length > 0 && segment !== '.')
    .join('/');
}

function joinBaseAndRelativePath(
  baseDir: string,
  relativePath: string
): string {
  if (relativePath.length === 0) {
    return baseDir;
  }
  return `${baseDir.replace(/[/\\]+$/, '')}/${relativePath}`;
}

async function resolveBundledRelativePath(
  safeRelativePath: string
): Promise<string> {
  const resolvedAssetPath = await SherpaOnnx.resolveBundledAssetPath(
    safeRelativePath
  );
  if (!resolvedAssetPath?.trim()) {
    createFileIOError(
      FileIOErrorCode.NOT_FOUND,
      `Bundled asset path not found: ${safeRelativePath}`
    );
  }
  return resolvedAssetPath;
}

function toFileIOResolveError(error: unknown): Error {
  if (error instanceof Error) {
    const code = nativeErrorCode(error);
    if (code !== undefined && code.startsWith('FILEIO_')) {
      return error;
    }

    const resolvedCode = code ?? FileIOErrorCode.RESOLVE_FAILED;
    return sdkError(resolvedCode, error.message, { cause: error });
  }

  return sdkError(FileIOErrorCode.RESOLVE_FAILED, String(error));
}

function fileSourceErrorCode(error: unknown): string | undefined {
  return error instanceof Error ? nativeErrorCode(error) : undefined;
}

function isFatalAutoResolveError(error: unknown): boolean {
  const code = fileSourceErrorCode(error);
  return (
    code === FileIOErrorCode.INVALID_ARGUMENT ||
    code === FileIOErrorCode.PATH_TRAVERSAL_BLOCKED
  );
}

function autoTryTargetLabel(target: FileSourceAutoTryTarget): string {
  if (typeof target === 'string') {
    return target;
  }
  return `pad:${target.pad}`;
}

function fileSourceFromAutoTryTarget(
  target: FileSourceAutoTryTarget,
  path: string
): ConcreteFileSource {
  if (target === 'fs') {
    return { kind: 'fs', path };
  }
  if (typeof target === 'object') {
    return { kind: 'pad', packName: target.pad, path };
  }
  return { kind: 'app', base: target, path };
}

function validateAutoFileSource(source: {
  kind: 'auto';
  path: string;
  tryOrder?: FileSourceAutoTryTarget[];
}): void {
  if (!source.tryOrder || source.tryOrder.length === 0) {
    createFileIOError(
      FileIOErrorCode.INVALID_ARGUMENT,
      "FileSource kind 'auto' requires a non-empty tryOrder array"
    );
  }

  for (const target of source.tryOrder!) {
    if (typeof target === 'object' && !target.pad?.trim()) {
      createFileIOError(
        FileIOErrorCode.INVALID_ARGUMENT,
        "FileSource tryOrder pad entry requires a non-empty 'pad' pack name"
      );
    }
  }
}

async function isUsableModelDirectory(modelDir: string): Promise<boolean> {
  const trimmed = modelDir.trim();
  if (!trimmed) {
    return false;
  }
  try {
    return await exists(trimmed);
  } catch {
    return false;
  }
}

async function isUsableModelFile(filePath: string): Promise<boolean> {
  const trimmed = filePath.trim();
  if (!trimmed) {
    return false;
  }
  try {
    return await exists(trimmed);
  } catch {
    return false;
  }
}

let modelFileCacheCounter = 0;

async function materializeUriFileSourceToCache(
  source: Extract<FileSource, { kind: 'contentUri' | 'securityScoped' }>
): Promise<string> {
  const cacheName = `model_file_${Date.now()}_${++modelFileCacheCounter}`;
  const displayName = source.displayName?.trim();
  const destPath =
    displayName && displayName.length > 0
      ? `tmp/${cacheName}_${displayName.replace(/[/\\]/g, '_')}`
      : `tmp/${cacheName}`;
  const result = await SherpaOnnx.copyFile(
    source,
    { kind: 'app', base: 'tmp', path: destPath },
    true,
    true,
    `resolve_model_file_${++modelFileCacheCounter}`
  );
  if (result.outputKind !== 'fs' || !result.outputPath?.trim()) {
    createFileIOError(
      FileIOErrorCode.RESOLVE_FAILED,
      `Failed to materialize ${source.kind} source to a readable file path`
    );
  }
  return result.outputPath;
}

async function resolveConcreteFileSourceForModelFile(
  source: ConcreteFileSource
): Promise<string> {
  switch (source.kind) {
    case 'fs': {
      const path = source.path.trim();
      if (!path) {
        createFileIOError(
          FileIOErrorCode.INVALID_ARGUMENT,
          "FileSource kind 'fs' requires a non-empty path"
        );
      }
      if (!(await isUsableModelFile(path))) {
        createFileIOError(
          FileIOErrorCode.NOT_FOUND,
          `Model file not found: ${path}`
        );
      }
      return path;
    }

    case 'app': {
      const safeRelativePath = normalizeRelativePathForDetect(
        source.path,
        'app'
      );
      if (source.base === 'apkAsset' || source.base === 'appBundle') {
        if (source.base === 'apkAsset' && platformOs() !== 'android') {
          createFileIOError(
            FileIOErrorCode.UNSUPPORTED_ON_PLATFORM,
            'app:apkAsset is supported on Android only. Use app:appBundle or fs on this platform.'
          );
        }
        if (source.base === 'appBundle' && platformOs() !== 'ios') {
          createFileIOError(
            FileIOErrorCode.UNSUPPORTED_ON_PLATFORM,
            'app:appBundle is supported on iOS only. Use app:apkAsset or fs on this platform.'
          );
        }
        const resolved = await resolveBundledRelativePath(safeRelativePath);
        if (!(await isUsableModelFile(resolved))) {
          createFileIOError(
            FileIOErrorCode.NOT_FOUND,
            `Bundled model file not found: ${safeRelativePath}`
          );
        }
        return resolved;
      }
      const baseDir = await SherpaOnnx.resolveAppBaseDir(source.base);
      const fullPath = joinBaseAndRelativePath(baseDir, safeRelativePath);
      if (!(await isUsableModelFile(fullPath))) {
        createFileIOError(
          FileIOErrorCode.NOT_FOUND,
          `Model file not found: ${fullPath}`
        );
      }
      return fullPath;
    }

    case 'pad': {
      if (platformOs() !== 'android') {
        createFileIOError(
          FileIOErrorCode.UNSUPPORTED_ON_PLATFORM,
          'pad is supported on Android only.'
        );
      }
      const safeRelativePath = normalizeRelativePathForDetect(
        source.path,
        'pad'
      );
      const packPath = await SherpaOnnx.getAssetPackPath(source.packName);
      if (!packPath) {
        createFileIOError(
          FileIOErrorCode.RESOLVE_FAILED,
          `Play Asset Delivery pack not available: ${source.packName}`
        );
      }
      const fullPath = joinBaseAndRelativePath(packPath, safeRelativePath);
      if (!(await isUsableModelFile(fullPath))) {
        createFileIOError(
          FileIOErrorCode.NOT_FOUND,
          `Model file not found in pack ${source.packName}: ${fullPath}`
        );
      }
      return fullPath;
    }

    case 'contentUri':
    case 'securityScoped':
      return materializeUriFileSourceToCache(source);

    default:
      return createFileIOError(
        FileIOErrorCode.INVALID_ARGUMENT,
        `Unknown FileSource kind '${String(
          (source as { kind?: unknown }).kind
        )}'`
      );
  }
}

async function resolveAutoFileSourceForModelFile(source: {
  kind: 'auto';
  path: string;
  tryOrder: FileSourceAutoTryTarget[];
}): Promise<string> {
  validateAutoFileSource(source);

  const attemptErrors: string[] = [];

  for (const target of source.tryOrder) {
    const label = autoTryTargetLabel(target);
    try {
      const concrete = fileSourceFromAutoTryTarget(target, source.path);
      const resolved = await resolveConcreteFileSourceForModelFile(concrete);
      if (!(await isUsableModelFile(resolved))) {
        attemptErrors.push(`${label}: file not found (${resolved})`);
        continue;
      }
      return resolved;
    } catch (error) {
      if (isFatalAutoResolveError(error)) {
        throw toFileIOResolveError(error);
      }
      const message = error instanceof Error ? error.message : String(error);
      attemptErrors.push(`${label}: ${message}`);
    }
  }

  createFileIOError(
    FileIOErrorCode.NOT_FOUND,
    `No FileSource location matched file path "${
      source.path
    }". tryOrder=[${source.tryOrder
      .map(autoTryTargetLabel)
      .join(', ')}]. ${attemptErrors.join(' | ')}`
  );
}

async function resolveConcreteFileSourceForDetect(
  source: ConcreteFileSource
): Promise<ResolvedDetectInput> {
  switch (source.kind) {
    case 'fs': {
      if (isDirectModelFilePath(source.path)) {
        return {
          modelDir: getDirectoryOfPath(source.path),
          assetName: deriveAssetName(source.path),
        };
      }
      const modelDir = await resolveActualModelDir(source.path);
      return { modelDir, assetName: deriveAssetName(source.path) };
    }

    case 'app': {
      const safeRelativePath = normalizeRelativePathForDetect(
        source.path,
        'app'
      );
      if (source.base === 'apkAsset') {
        if (platformOs() !== 'android') {
          createFileIOError(
            FileIOErrorCode.UNSUPPORTED_ON_PLATFORM,
            'app:apkAsset is supported on Android only. Use app:appBundle or fs on this platform.'
          );
        }
        const resolvedAssetPath = await resolveBundledRelativePath(
          safeRelativePath
        );
        if (isDirectModelFilePath(resolvedAssetPath)) {
          return {
            modelDir: getDirectoryOfPath(resolvedAssetPath),
            assetName: deriveAssetName(source.path),
          };
        }
        const modelDir = await resolveActualModelDir(resolvedAssetPath);
        return { modelDir, assetName: deriveAssetName(source.path) };
      }
      if (source.base === 'appBundle') {
        if (platformOs() !== 'ios') {
          createFileIOError(
            FileIOErrorCode.UNSUPPORTED_ON_PLATFORM,
            'app:appBundle is supported on iOS only. Use app:apkAsset or fs on this platform.'
          );
        }
        const resolvedAssetPath = await resolveBundledRelativePath(
          safeRelativePath
        );
        if (isDirectModelFilePath(resolvedAssetPath)) {
          return {
            modelDir: getDirectoryOfPath(resolvedAssetPath),
            assetName: deriveAssetName(source.path),
          };
        }
        const modelDir = await resolveActualModelDir(resolvedAssetPath);
        return { modelDir, assetName: deriveAssetName(source.path) };
      }
      const baseDir = await SherpaOnnx.resolveAppBaseDir(source.base);
      const fullPath = joinBaseAndRelativePath(baseDir, safeRelativePath);
      if (isDirectModelFilePath(fullPath)) {
        return {
          modelDir: getDirectoryOfPath(fullPath),
          assetName: deriveAssetName(source.path),
        };
      }
      const modelDir = await resolveActualModelDir(fullPath);
      return { modelDir, assetName: deriveAssetName(source.path) };
    }

    case 'pad': {
      if (platformOs() !== 'android') {
        createFileIOError(
          FileIOErrorCode.UNSUPPORTED_ON_PLATFORM,
          'pad is supported on Android only.'
        );
      }
      const safeRelativePath = normalizeRelativePathForDetect(
        source.path,
        'pad'
      );
      const packPath = await SherpaOnnx.getAssetPackPath(source.packName);
      if (!packPath) {
        createFileIOError(
          FileIOErrorCode.RESOLVE_FAILED,
          `Play Asset Delivery pack not available: ${source.packName}`
        );
      }
      const fullPath = joinBaseAndRelativePath(packPath, safeRelativePath);
      if (isDirectModelFilePath(fullPath)) {
        return {
          modelDir: getDirectoryOfPath(fullPath),
          assetName: deriveAssetName(source.path),
        };
      }
      const modelDir = await resolveActualModelDir(fullPath);
      return { modelDir, assetName: deriveAssetName(source.path) };
    }

    case 'contentUri':
      return { modelDir: '', assetName: deriveAssetNameFromUri(source.uri) };

    case 'securityScoped':
      return { modelDir: '', assetName: deriveAssetNameFromUri(source.uri) };
  }
}

async function resolveAutoFileSourceForDetect(source: {
  kind: 'auto';
  path: string;
  tryOrder: FileSourceAutoTryTarget[];
}): Promise<ResolvedDetectInput> {
  validateAutoFileSource(source);

  const attemptErrors: string[] = [];

  for (const target of source.tryOrder) {
    const label = autoTryTargetLabel(target);
    try {
      const concrete = fileSourceFromAutoTryTarget(target, source.path);
      const resolved = await resolveConcreteFileSourceForDetect(concrete);
      if (!(await isUsableModelDirectory(resolved.modelDir))) {
        attemptErrors.push(
          `${label}: directory not found (${resolved.modelDir})`
        );
        continue;
      }
      return resolved;
    } catch (error) {
      if (isFatalAutoResolveError(error)) {
        throw toFileIOResolveError(error);
      }
      const message = error instanceof Error ? error.message : String(error);
      attemptErrors.push(`${label}: ${message}`);
    }
  }

  createFileIOError(
    FileIOErrorCode.NOT_FOUND,
    `No FileSource location matched path "${
      source.path
    }". tryOrder=[${source.tryOrder
      .map(autoTryTargetLabel)
      .join(', ')}]. ${attemptErrors.join(' | ')}`
  );
}

async function resolveForDetect(
  source: FileSource
): Promise<ResolvedDetectInput> {
  try {
    if (source.kind === 'auto') {
      return await resolveAutoFileSourceForDetect(source);
    }
    return await resolveConcreteFileSourceForDetect(source);
  } catch (error) {
    throw toFileIOResolveError(error);
  }
}

async function resolveForModelDir(source: FileSource): Promise<string> {
  if (source.kind === 'contentUri' || source.kind === 'securityScoped') {
    createFileIOError(
      FileIOErrorCode.UNSUPPORTED_ON_PLATFORM,
      `Model initialization does not support source kind '${source.kind}'. Use a directory-backed source such as 'fs', 'app', or 'pad'.`
    );
  }

  // If source is a direct file path (e.g. fs: '/path/to/model.onnx'), resolve to the file itself
  if (source.kind === 'fs' && isDirectModelFilePath(source.path)) {
    return source.path.trim();
  }

  const resolved = await resolveForDetect(source);
  const modelDir = resolved.modelDir.trim();
  if (modelDir.length > 0) {
    return modelDir;
  }

  createFileIOError(
    FileIOErrorCode.RESOLVE_FAILED,
    `Unable to resolve a local model directory for source kind '${source.kind}'.`
  );
}

async function resolveForModelFile(source: FileSource): Promise<string> {
  try {
    if (!isFileSource(source)) {
      createFileIOError(
        FileIOErrorCode.INVALID_ARGUMENT,
        `Expected a FileSource object with a 'kind', got ${
          source === null ? 'null' : typeof source
        }`
      );
    }
    if (source.kind === 'auto') {
      return await resolveAutoFileSourceForModelFile(source);
    }
    return await resolveConcreteFileSourceForModelFile(source);
  } catch (error) {
    throw toFileIOResolveError(error);
  }
}

/**
 * How {@link resolveFileSource} maps a {@link FileSource}:
 * - `'detect'` — `modelDir` + `assetName` for native detect methods ({@link ResolvedDetectInput});
 * - `'dir'` — the local model directory (or the model file itself for a direct `.onnx` / `.ort`
 *   path) for engine initialization; `contentUri` / `securityScoped` are not accepted;
 * - `'file'` — the absolute path of one model file (`contentUri` / `securityScoped` are copied
 *   to the cache first);
 * - `'files'` — every value of a `Record<string, FileSource>` resolved as `'file'` (parallel).
 */
export type FileSourceResolveMode = 'detect' | 'dir' | 'file' | 'files';

/**
 * The one resolver of a {@link FileSource} to native model inputs; `kind: 'auto'` tries its
 * `tryOrder` and uses the first location that resolves.
 *
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — malformed `FileSource` or empty `auto.tryOrder`.
 * @throws {Error} `FILEIO_NOT_FOUND` — no matching path or URI exists.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source kind is not valid on this OS (or, for `'dir'`, a `contentUri` / `securityScoped` source).
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source could not be opened or resolved to a model path.
 * @throws {Error} `FILEIO_PATH_TRAVERSAL_BLOCKED` — `app`/`pad` path escaped the base dir whitelist.
 */
export async function resolveFileSource(
  source: FileSource,
  mode: 'detect'
): Promise<ResolvedDetectInput>;
export async function resolveFileSource(
  source: FileSource,
  mode: 'dir' | 'file'
): Promise<string>;
export async function resolveFileSource(
  sources: Record<string, FileSource>,
  mode: 'files'
): Promise<Record<string, string>>;
export async function resolveFileSource(
  source: FileSource | Record<string, FileSource>,
  mode: FileSourceResolveMode
): Promise<ResolvedDetectInput | string | Record<string, string>> {
  switch (mode) {
    case 'detect':
      return resolveForDetect(source as FileSource);
    case 'dir':
      return resolveForModelDir(source as FileSource);
    case 'file':
      return resolveForModelFile(source as FileSource);
    case 'files': {
      const entries = Object.entries(source as Record<string, FileSource>);
      const resolved = await Promise.all(
        entries.map(
          async ([key, value]) =>
            [key, await resolveForModelFile(value)] as const
        )
      );
      return Object.fromEntries(resolved);
    }
    default: {
      const unknownMode: never = mode;
      return createFileIOError(
        FileIOErrorCode.INVALID_ARGUMENT,
        `Unknown FileSource resolve mode '${String(unknownMode)}'`
      );
    }
  }
}
