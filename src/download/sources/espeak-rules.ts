/** Directory of the removed espeak-ng phonemizer that older packs still carry. */
export const ESPEAK_DATA_DIR = 'espeak-ng-data';

/**
 * True for a path inside an `espeak-ng-data` directory. The SDK never reads that data
 * (upstream removed espeak-ng) and it is GPL-licensed, so downloads leave it out.
 */
export function isEspeakDataPath(relativePath: string): boolean {
  const segments = relativePath
    .trim()
    .replace(/\\/g, '/')
    .split('/')
    .filter(Boolean);
  return segments.slice(0, -1).includes(ESPEAK_DATA_DIR);
}
