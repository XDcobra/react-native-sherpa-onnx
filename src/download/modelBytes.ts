import type { ModelMeta } from './types';

/** Size of the archive (first asset); falls back to the total size of the entry. */
export function getArchiveBytes(model: ModelMeta): number {
  const primary = model.assets[0]?.bytes;
  if (typeof primary === 'number' && primary > 0) {
    return primary;
  }
  return Math.max(0, model.bytes);
}
