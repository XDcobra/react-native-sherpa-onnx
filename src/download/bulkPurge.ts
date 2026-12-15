import { makeModelOperationKey } from './activeModelOperations';
import {
  deleteIncompleteDownload,
  getIncompleteDownloads,
} from './downloadTask';
import {
  deleteModel,
  listDownloadedModels,
  listSourceDirs,
} from './localModels';
import {
  deleteIncompleteExtraction,
  getIncompleteExtractions,
} from './modelExtraction';
import { getArchivePath, sanitizeSourceId } from './paths';
import { getProtectedKeys } from './protectedModelKeys';
import { resolveSourceIdForCategory } from './sourceResolution';
import { ModelCategory } from './types';
import { removeFileTree } from './removeFileTree';

export type PurgeAllResult = {
  deletedComplete: number;
  deletedIncompleteDownloads: number;
  deletedIncompleteExtractions: number;
  skippedProtected: number;
};

function sourceIdForFolder(folder: string, recordedSource: unknown): string {
  return typeof recordedSource === 'string' &&
    sanitizeSourceId(recordedSource) === folder
    ? recordedSource
    : folder;
}

/**
 * Deletes completed and incomplete artifacts across all categories,
 * except keys in `protectKeys`.
 */
export async function purgeAll(opts?: {
  protectKeys?: ReadonlySet<string>;
}): Promise<PurgeAllResult> {
  const protect = opts?.protectKeys ?? (await getProtectedKeys());

  const result: PurgeAllResult = {
    deletedComplete: 0,
    deletedIncompleteDownloads: 0,
    deletedIncompleteExtractions: 0,
    skippedProtected: 0,
  };

  // Language identification downloads share STT's storage.
  const categories = Object.values(ModelCategory).filter(
    (category) => category !== ModelCategory.LanguageId
  );
  const isProtected = (
    category: ModelCategory,
    modelId: string,
    sourceId: string
  ) =>
    protect.has(makeModelOperationKey(category, modelId, sourceId)) ||
    (category === ModelCategory.Stt &&
      protect.has(
        makeModelOperationKey(ModelCategory.LanguageId, modelId, sourceId)
      ));

  for (const category of categories) {
    const downloaded = await listDownloadedModels(category);

    for (const model of downloaded) {
      const sourceId = model.sourceId;
      if (isProtected(category, model.id, sourceId)) {
        result.skippedProtected += 1;
        continue;
      }

      await deleteModel(category, model.id, sourceId);
      result.deletedComplete += 1;
    }
  }

  for (const category of categories) {
    for (const dir of await listSourceDirs(category)) {
      const sourceId = dir.replace(/\/+$/, '').split('/').pop();
      if (
        !sourceId ||
        sanitizeSourceId(sourceId) !== sourceId ||
        (sourceId === 'default' &&
          resolveSourceIdForCategory(category, sourceId) !== sourceId)
      ) {
        continue;
      }
      const incomplete = await getIncompleteDownloads(category, {
        source: sourceId,
      });

      for (const state of incomplete) {
        const effectiveSourceId = sourceIdForFolder(
          sourceId,
          state.phase === 'failed' ? state.sourceId : state.model.sourceId
        );
        if (
          isProtected(category, state.modelId, effectiveSourceId) ||
          isProtected(category, state.modelId, sourceId)
        ) {
          result.skippedProtected += 1;
          continue;
        }

        await deleteIncompleteDownload(
          category,
          state.modelId,
          effectiveSourceId
        );
        result.deletedIncompleteDownloads += 1;
      }
      const extractions = await getIncompleteExtractions(category, {
        source: sourceId,
      });

      for (const extraction of extractions) {
        const effectiveSourceId = sourceIdForFolder(
          sourceId,
          extraction.model?.sourceId
        );
        if (
          isProtected(category, extraction.modelId, effectiveSourceId) ||
          isProtected(category, extraction.modelId, sourceId)
        ) {
          result.skippedProtected += 1;
          continue;
        }

        await deleteIncompleteExtraction(
          category,
          extraction.modelId,
          effectiveSourceId
        );

        try {
          const archivePath = getArchivePath(
            category,
            extraction.modelId,
            extraction.model.layout,
            extraction.model.assets,
            effectiveSourceId
          );
          await removeFileTree(archivePath);
        } catch {
          // non-fatal
        }

        result.deletedIncompleteExtractions += 1;
      }
    }
  }

  return result;
}
