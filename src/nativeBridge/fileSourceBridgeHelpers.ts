import type { FileSource } from '../fileio/types';
import { isFileSource } from '../fileio/isFileSource';
import { resolveFileSourceForModelFile } from '../detect/resolveModelInput';
import { sdkError } from '../sdkError';

/** Where a FileSource option comes from: the module error code and the option key named in the error. */
export type FileSourceOptionContext = {
  errorCode: string;
  key: string;
};

function assertOptionFileSource(
  value: unknown,
  { errorCode, key }: FileSourceOptionContext
): FileSource {
  if (!isFileSource(value)) {
    throw sdkError(
      errorCode,
      `${key} must be a FileSource object (for example { kind: 'fs', path }), got ${
        value === null ? 'null' : typeof value
      }`
    );
  }
  return value;
}

export async function resolveOptionalFileSourcePath(
  source: FileSource | undefined,
  context: FileSourceOptionContext
): Promise<string | undefined> {
  if (source === undefined) {
    return undefined;
  }
  return resolveFileSourceForModelFile(assertOptionFileSource(source, context));
}

export async function resolveOptionalFileSourceList(
  sources: FileSource | readonly FileSource[] | undefined,
  context: FileSourceOptionContext
): Promise<string | undefined> {
  if (sources === undefined) {
    return undefined;
  }
  const list = Array.isArray(sources) ? sources : [sources];
  if (list.length === 0) {
    return undefined;
  }
  const paths = await Promise.all(
    list.map((source) =>
      resolveFileSourceForModelFile(assertOptionFileSource(source, context))
    )
  );
  return paths.join(',');
}
