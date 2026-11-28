import { exists, mkdir, readDir, unlink } from '@dr.pogodin/react-native-fs';
import { ESPEAK_DATA_DIR } from './sources/supplement-rules';

/**
 * Removes the contents of the top-level `espeak-ng-data` directory of an extracted pack
 * and leaves the empty directory behind.
 *
 * The extraction itself is native and writes every archive entry, so the directory is
 * emptied right after it (one place for both platforms). The empty directory stays on
 * purpose: `isEnglishLexiconNeeded` reads it as "this pack was built for espeak-ng", and
 * the supplement check (also when an installed pack is repaired later) needs that.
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
    await unlink(entry.path);
  }
  // Defensive: a platform that failed to keep the directory still leaves the marker.
  if (!(await exists(dir))) {
    await mkdir(dir);
  }
  return true;
}
