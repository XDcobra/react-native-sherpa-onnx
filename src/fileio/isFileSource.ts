import type { FileSource } from './types';

const CONCRETE_KINDS: ReadonlySet<string> = new Set([
  'fs',
  'app',
  'contentUri',
  'securityScoped',
  'pad',
]);

const APP_BASE_DIRS: ReadonlySet<string> = new Set([
  'cache',
  'documents',
  'files',
  'tmp',
  'externalFiles',
  'apkAsset',
  'appBundle',
]);

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value);
}

function isNonEmptyString(value: unknown): value is string {
  return typeof value === 'string' && value.trim().length > 0;
}

/**
 * Structural check: a non-null object with a string `kind`. Accepts every
 * FileSource discriminant including `auto` (model path resolution); it does not
 * validate the remaining fields.
 */
export function isFileSource(value: unknown): value is FileSource {
  return isRecord(value) && typeof value.kind === 'string';
}

/**
 * Like {@link isFileSource} but only for concrete kinds (`auto` is rejected):
 * `fs`, `app`, `contentUri`, `securityScoped` and `pad`.
 */
export function isConcreteFileSource(value: unknown): value is FileSource {
  return isRecord(value) && CONCRETE_KINDS.has(value.kind as string);
}

/**
 * Deep check of a concrete FileSource: the kind plus every field that kind
 * requires (non-empty paths/uris, a known `app` base). `auto` is rejected.
 */
export function isValidFileSource(value: unknown): value is FileSource {
  if (!isRecord(value)) return false;
  switch (value.kind) {
    case 'fs':
      return isNonEmptyString(value.path);
    case 'app':
      return (
        typeof value.base === 'string' &&
        APP_BASE_DIRS.has(value.base) &&
        isNonEmptyString(value.path)
      );
    case 'contentUri':
    case 'securityScoped':
      return isNonEmptyString(value.uri);
    case 'pad':
      return isNonEmptyString(value.packName) && isNonEmptyString(value.path);
    default:
      return false;
  }
}
