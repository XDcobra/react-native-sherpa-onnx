import type { ModelCategory } from './types';

/**
 * Ref-count map keyed by `category:modelId`. A key is active (protected
 * from bulk delete) as long as its count is > 0.
 */
const activePostProcessCounts = new Map<string, number>();

export function makeModelOperationKey(
  category: ModelCategory,
  modelId: string,
  sourceId = 'default'
): string {
  return `${category}:${sourceId}:${modelId}`;
}

export function registerActivePostProcess(
  category: ModelCategory,
  modelId: string,
  sourceId = 'default'
): void {
  const key = makeModelOperationKey(category, modelId, sourceId);
  activePostProcessCounts.set(key, (activePostProcessCounts.get(key) ?? 0) + 1);
}

export function unregisterActivePostProcess(
  category: ModelCategory,
  modelId: string,
  sourceId = 'default'
): void {
  const key = makeModelOperationKey(category, modelId, sourceId);
  const count = activePostProcessCounts.get(key) ?? 0;

  if (count <= 1) {
    activePostProcessCounts.delete(key);
    return;
  }

  activePostProcessCounts.set(key, count - 1);
}

const supplementFetchKeys = new Set<string>();

/** Marks the supplements step of a post-process, where a pause keeps the extracted model. */
export function setSupplementsFetching(
  category: ModelCategory,
  modelId: string,
  sourceId: string | undefined,
  active: boolean
): void {
  const key = makeModelOperationKey(category, modelId, sourceId);
  if (active) {
    supplementFetchKeys.add(key);
  } else {
    supplementFetchKeys.delete(key);
  }
}

export function isSupplementsFetching(
  category: ModelCategory,
  modelId: string,
  sourceId: string | undefined
): boolean {
  return supplementFetchKeys.has(
    makeModelOperationKey(category, modelId, sourceId)
  );
}

export function getActivePostProcessKeys(): ReadonlySet<string> {
  return new Set(activePostProcessCounts.keys());
}
