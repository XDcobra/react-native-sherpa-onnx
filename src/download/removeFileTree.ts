import SherpaOnnx from '../NativeSherpaOnnx';

/**
 * The SDK's one delete of model and download paths (a model directory, a temp directory, an
 * archive, a state or cache file): removes a file, a symbolic link or a directory with everything
 * below it in one native call, never following a symbolic link — a link an archive left behind is
 * removed, not what it points to. Resolves also when nothing is there; rejects with a FILEIO_* code
 * on the first entry that could not be removed.
 */
export function removeFileTree(path: string): Promise<void> {
  return SherpaOnnx.removeFileTree(path);
}
