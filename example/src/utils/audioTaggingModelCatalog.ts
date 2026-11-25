/**
 * Audio Tagging model discovery + path resolution.
 */

import { DocumentDirectoryPath } from '@dr.pogodin/react-native-fs';
import {
  getAssetPackPath,
  listAssetModels,
  listModelsAtPath,
} from 'react-native-sherpa-onnx/utils';
import {
  listDownloadedModels,
  ModelCategory,
  type ModelMeta,
} from 'react-native-sherpa-onnx/download';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  getBundledModelFileSource,
  getFileModelPath,
  getModelDisplayName,
} from '../modelConfig';
import { RECOMMENDED_MODEL_IDS } from './recommendedModels';

const PAD_PACK_NAME = 'sherpa_models';

const RECOMMENDED_AUDIO_TAGGING_MODEL_IDS =
  RECOMMENDED_MODEL_IDS[ModelCategory.AudioTagging] ?? [];

export type AudioTaggingModelEntry = {
  id: string;
  label: string;
  recommended?: boolean;
};

export type AudioTaggingCatalogSnapshot = {
  entries: AudioTaggingModelEntry[];
  padModelIds: string[];
  padModelsPath: string | null;
  bundledFolders: string[];
  downloadedIds: string[];
};

export function isAudioTaggingModelFolder(
  folder: string,
  hint: string
): boolean {
  if (
    hint === 'audiotagging' ||
    hint === 'audio_tagging' ||
    hint === 'audioTagging'
  ) {
    return true;
  }
  const normalized = folder.toLowerCase();
  return (
    normalized.includes('audio-tagging') ||
    normalized.includes('audio_tagging') ||
    normalized.includes('audiotagging') ||
    (normalized.includes('ced') && normalized.includes('tagging')) ||
    (normalized.includes('zipformer') && normalized.includes('tagging'))
  );
}

function getModelLabel(model: ModelMeta): string {
  const title = model.displayName?.trim();
  if (title && title.length > 0) {
    return title;
  }
  return getModelDisplayName(model.id);
}

function prioritizeEntries(
  entries: AudioTaggingModelEntry[],
  recommendedIds: string[] = []
): AudioTaggingModelEntry[] {
  const uniqueEntries = Array.from(
    new Map(entries.map((entry) => [entry.id, entry])).values()
  );
  const recommendedSet = new Set(recommendedIds);
  const recommended: AudioTaggingModelEntry[] = [];
  const remaining: AudioTaggingModelEntry[] = [];

  for (const entry of uniqueEntries) {
    if (recommendedSet.has(entry.id)) {
      recommended.push({ ...entry, recommended: true });
      continue;
    }
    remaining.push(entry);
  }

  recommended.sort(
    (left, right) =>
      recommendedIds.indexOf(left.id) - recommendedIds.indexOf(right.id)
  );
  remaining.sort((left, right) => left.label.localeCompare(right.label));

  return [...recommended, ...remaining];
}

export type AudioTaggingModelPathContext = {
  padModelIds: string[];
  padModelsPath: string | null;
  bundledFolders: string[];
  downloadedIds: Set<string>;
};

export function createAudioTaggingModelPathContext(
  snapshot: AudioTaggingCatalogSnapshot
): AudioTaggingModelPathContext {
  return {
    padModelIds: snapshot.padModelIds,
    padModelsPath: snapshot.padModelsPath,
    bundledFolders: snapshot.bundledFolders,
    downloadedIds: new Set(snapshot.downloadedIds),
  };
}

export function getAudioTaggingModelPathConfig(
  modelId: string,
  ctx: AudioTaggingModelPathContext
): FileSource {
  if (ctx.padModelIds.includes(modelId)) {
    return ctx.padModelsPath
      ? getFileModelPath(modelId, ModelCategory.AudioTagging, ctx.padModelsPath)
      : getFileModelPath(modelId, ModelCategory.AudioTagging);
  }
  if (ctx.downloadedIds.has(modelId)) {
    return getFileModelPath(modelId, ModelCategory.AudioTagging);
  }
  if (ctx.bundledFolders.includes(modelId)) {
    return getBundledModelFileSource(modelId);
  }
  return getBundledModelFileSource(modelId);
}

export async function loadAudioTaggingModelCatalog(): Promise<AudioTaggingCatalogSnapshot> {
  const assetModels = await listAssetModels();
  const bundledIds = assetModels
    .filter((model) => isAudioTaggingModelFolder(model.folder, model.hint))
    .map((model) => model.folder);

  let resolvedPadPath: string | null = null;
  let padIds: string[] = [];
  try {
    const padPathFromNative = await getAssetPackPath(PAD_PACK_NAME);
    const fallbackPath = `${DocumentDirectoryPath}/models`;
    const basePath = padPathFromNative ?? fallbackPath;
    const padModels = await listModelsAtPath(basePath);
    padIds = (padModels || [])
      .filter((model) => isAudioTaggingModelFolder(model.folder, model.hint))
      .map((model) => model.folder);
    if (padIds.length > 0) {
      resolvedPadPath = basePath;
    }
  } catch {
    padIds = [];
  }

  const downloaded = await listDownloadedModels(ModelCategory.AudioTagging);
  const downloadedIds = downloaded.map((model) => model.id);
  const metaById = new Map(
    downloaded.map((model) => [model.id, model] as const)
  );

  const combinedIds: string[] = [];
  const pushId = (id: string) => {
    if (!combinedIds.includes(id)) {
      combinedIds.push(id);
    }
  };
  for (const id of padIds) {
    pushId(id);
  }
  for (const id of bundledIds) {
    pushId(id);
  }
  for (const id of downloadedIds) {
    pushId(id);
  }

  const entries = prioritizeEntries(
    combinedIds.map((id) => {
      const meta = metaById.get(id);
      return {
        id,
        label: meta ? getModelLabel(meta) : getModelDisplayName(id),
      };
    }),
    RECOMMENDED_AUDIO_TAGGING_MODEL_IDS
  );

  return {
    entries,
    padModelIds: padIds,
    padModelsPath: resolvedPadPath,
    bundledFolders: bundledIds,
    downloadedIds,
  };
}
