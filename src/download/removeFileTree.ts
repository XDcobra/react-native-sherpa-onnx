import SherpaOnnx from '../NativeSherpaOnnx';
import { FileIOErrorCode } from '../fileio/types';
import { sdkError } from '../sdkError';

/**
 * The SDK's one delete of model and download paths (a model directory, a temp directory, an
 * archive, a state or cache file): removes a file, a symbolic link or a directory with everything
 * below it in one native call, never following a symbolic link — a link an archive left behind is
 * removed, not what it points to. Resolves also when nothing is there; rejects with a FILEIO_* code
 * on the first entry that could not be removed. A path with a NUL character is refused with
 * `FILEIO_INVALID_ARGUMENT` before it reaches the native side (a C string would end at the NUL and
 * name another path).
 *
 * @internal Used by the SDK's own download code; not part of the public API.
 */
export function removeFileTree(path: string): Promise<void> {
  if (typeof path !== 'string' || path.includes('\0')) {
    return Promise.reject(
      sdkError(
        FileIOErrorCode.INVALID_ARGUMENT,
        'Not a removable path: it must be a string without a NUL character'
      )
    );
  }
  return SherpaOnnx.removeFileTree(path);
}
