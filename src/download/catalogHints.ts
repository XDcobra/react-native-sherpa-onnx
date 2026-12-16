import {
  categoryUsesCatalogDetect,
  type CatalogDetectCategory,
} from './catalogDetectCategories';
export {
  categoryUsesCatalogDetect,
  type CatalogDetectCategory,
} from './catalogDetectCategories';
import {
  detectModelsBatch,
  detectModelResultMatchesCategory,
  type DetectModelMatchedResult,
} from '../detect';
import { parseQnnReleaseName } from './qnnRelease';
import {
  ModelCategory,
  type ModelMeta,
  type Quantization,
  type SizeTier,
} from './types';

/** Name-only detect output merged into {@link ModelMeta} at registry refresh. */
export type CatalogDetectHint = {
  modelType: string;
  languages: string[];
  quantization: Quantization;
  sizeTier: SizeTier;
  isStreaming: boolean;
  isHardwareSpecificUnsupported?: boolean;
};

function unknownCatalogHint(): CatalogDetectHint {
  return {
    modelType: 'unknown',
    languages: [],
    quantization: 'unknown',
    sizeTier: 'unknown',
    isStreaming: false,
  };
}

function matchedResultToCatalogHint(
  result: DetectModelMatchedResult
): CatalogDetectHint {
  return {
    modelType: result.modelType,
    languages: [...result.languages],
    quantization: result.quantization,
    sizeTier: result.sizeTier,
    isStreaming: result.isStreaming,
    ...(result.isHardwareSpecificUnsupported === true
      ? { isHardwareSpecificUnsupported: true }
      : {}),
  };
}

/**
 * Name-only native detect for every catalog id (no extracted file tree).
 * Uses {@link detectModelsBatch} internally; STT hits with QNN naming set
 * `supportsQnn` when building source models downstream.
 */
export async function buildCatalogHintsMap(
  category: CatalogDetectCategory,
  ids: string[]
): Promise<Map<string, CatalogDetectHint>> {
  const map = new Map<string, CatalogDetectHint>();
  if (ids.length === 0) {
    return map;
  }

  const results = await detectModelsBatch(ids.map((id) => ({ assetName: id })));

  for (let index = 0; index < ids.length; index += 1) {
    const id = ids[index]!;
    const result = results[index]!;
    if (result.matched && detectModelResultMatchesCategory(category, result)) {
      map.set(id, matchedResultToCatalogHint(result));
    } else {
      map.set(id, unknownCatalogHint());
    }
  }

  return map;
}

/**
 * Sources whose entries carry values the source declared itself (not derived from
 * the id), so a name-only detect must not overwrite them.
 */
const DECLARED_FIELDS_SOURCE_IDS = new Set(['huggingface']);

/** Derive the release hint independently of the native name-only detector. */
export function deriveQnnRelease<T extends ModelMeta>(
  category: ModelCategory,
  model: T
): T {
  if (category !== ModelCategory.Qnn) return model;

  const assetName = model.assets?.[0]?.relativePath?.split('/').pop();
  const qnnRelease = parseQnnReleaseName(assetName || model.id);
  const old = model.qnnRelease;
  if (
    old?.soc === qnnRelease?.soc &&
    old?.windowSec === qnnRelease?.windowSec &&
    old?.streaming === qnnRelease?.streaming &&
    old?.stem === qnnRelease?.stem
  ) {
    return model;
  }
  return { ...model, qnnRelease };
}

/**
 * Re-derives the detect fields (`modelType`, `languages`, `quantization`, `sizeTier`,
 * `isStreaming`) of already stored entries (catalog cache, installed manifests) with
 * the current name-only detect. Stored values are only a snapshot of whichever detect
 * ran when they were written; a later detect fix would otherwise stay invisible until
 * the entry is rebuilt. Entries the current detect does not recognise keep their stored
 * values. Returns the input array when nothing changed; never throws.
 */
export async function rederiveCatalogFields<T extends ModelMeta>(
  category: ModelCategory,
  storedModels: T[]
): Promise<T[]> {
  if (storedModels.length === 0 || !categoryUsesCatalogDetect(category)) {
    return storedModels;
  }
  const derived =
    category === ModelCategory.Qnn
      ? storedModels.map((model) => deriveQnnRelease(category, model))
      : storedModels;
  const models = derived.some((model, i) => model !== storedModels[i])
    ? derived
    : storedModels;

  const candidates = models.filter(
    (m) => !DECLARED_FIELDS_SOURCE_IDS.has(m.sourceId)
  );
  if (candidates.length === 0) {
    return models;
  }

  let results;
  try {
    results = await detectModelsBatch(
      candidates.map((m) => ({ assetName: m.id }))
    );
  } catch {
    return models;
  }

  const byId = new Map<string, DetectModelMatchedResult>();
  candidates.forEach((m, i) => {
    const result = results[i];
    if (result?.matched && detectModelResultMatchesCategory(category, result)) {
      byId.set(m.id, result);
    }
  });

  let changed = false;
  const out = models.map((m) => {
    const hit = byId.get(m.id);
    if (!hit) {
      return m;
    }
    const hint = matchedResultToCatalogHint(hit);
    if (
      m.modelType === hint.modelType &&
      m.isStreaming === hint.isStreaming &&
      m.quantization === hint.quantization &&
      m.sizeTier === hint.sizeTier &&
      JSON.stringify(m.languages ?? []) === JSON.stringify(hint.languages)
    ) {
      return m;
    }
    changed = true;
    return {
      ...m,
      modelType: hint.modelType,
      languages: hint.languages,
      quantization: hint.quantization,
      sizeTier: hint.sizeTier,
      isStreaming: hint.isStreaming,
    };
  });
  return changed ? out : models;
}
