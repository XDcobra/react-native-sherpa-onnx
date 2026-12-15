import { exists, mkdir, readDir } from '@dr.pogodin/react-native-fs';
import { ESPEAK_DATA_DIR } from './sources/espeak-rules';
import { removeFileTree } from './removeFileTree';

/**
 * Removes the contents of the top-level `espeak-ng-data` directory of an extracted pack
 * and leaves the empty directory behind.
 *
 * The extraction itself is native and writes every archive entry, so the directory is
 * emptied right after it (one place for both platforms).
 *
 * @returns Whether anything was removed.
 */
export async function pruneEspeakData(modelDir: string): Promise<boolean> {
  const dir = `${modelDir}/${ESPEAK_DATA_DIR}`;
  if (!(await exists(dir))) {
    return false;
  }
  const entries = await readDir(dir);
  if (entries.length === 0) {
    return false;
  }
  for (const entry of entries) {
    await removeFileTree(entry.path);
  }
  // Defensive: a platform that failed to keep the directory still leaves the marker.
  if (!(await exists(dir))) {
    await mkdir(dir);
  }
  return true;
}
