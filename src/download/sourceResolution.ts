import { getDefaultSourceForCategory } from './sources/registry';
import type { ModelCategory } from './types';

/**
 * Turns the `source` option of the download functions into a concrete source id.
 * An omitted `source` or `'default'` means the category's default source (see
 * `setDefaultSourceForCategory`); any other value is a source id and is used as is.
 *
 * Models can be installed from a source other than the default one (the catalog lookup
 * falls back to other sources). Functions that take a model id look up where it is
 * installed (see `getModelPath`); path helpers take the concrete `ModelMeta.sourceId`.
 */
export function resolveSourceIdForCategory(
  category: ModelCategory,
  source?: string | 'default'
): string {
  if (!source || source === 'default') {
    return getDefaultSourceForCategory(category);
  }
  return source;
}
