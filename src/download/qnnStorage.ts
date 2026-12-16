import {
  DocumentDirectoryPath,
  exists,
  mkdir,
  readDir,
} from '@dr.pogodin/react-native-fs';
import SherpaOnnx from '../NativeSherpaOnnx';
import { sdkError } from '../sdkError';
import { DownloadTaskErrorCode } from './sources/errors';
import { ModelCategory } from './types';

const legacyBase = `${DocumentDirectoryPath}/sherpa-onnx/models/qnn`;
const legacySources = `${legacyBase}/sources`;
const legacyEntriesBySource = new Map<string, Set<string>>();
let migration: Promise<void> | undefined;

export function getQnnModelsBaseDir(): string {
  const { noBackupDir } = SherpaOnnx.getConstants();
  if (!noBackupDir) {
    throw sdkError(
      DownloadTaskErrorCode.FILES_MISSING,
      'QNN no-backup storage is unavailable'
    );
  }
  return `${noBackupDir}/models/qnn`;
}

export function getLegacyQnnSourceDir(sourceSegment: string): string {
  return `${legacySources}/${sourceSegment}`;
}

export function getQnnSourcesRoots(): [string, string] {
  return [`${getQnnModelsBaseDir()}/sources`, legacySources];
}

function modelArtifacts(id: string): string[] {
  return [
    id,
    `.download-state-${id}.json`,
    `.download-failed-${id}.json`,
    `.extraction-state-${id}.json`,
    `.tmp-${id}-active`,
    `${id}.tar.bz2`,
    `${id}.onnx`,
  ];
}

export function usesLegacyQnnStorage(
  sourceSegment: string,
  id: string
): boolean {
  const entries = legacyEntriesBySource.get(sourceSegment);
  return !!entries && modelArtifacts(id).some((name) => entries.has(name));
}

export function forgetLegacyQnnModel(sourceSegment: string, id: string): void {
  const entries = legacyEntriesBySource.get(sourceSegment);
  for (const name of modelArtifacts(id)) entries?.delete(name);
}

async function tryRename(relativePath: string): Promise<boolean> {
  try {
    await SherpaOnnx.renameQnnStorageEntry(relativePath);
    return true;
  } catch (error) {
    console.warn(`Failed to migrate QNN storage entry ${relativePath}:`, error);
    return false;
  }
}

async function migrateQnnStorage(): Promise<void> {
  const [newSources] = getQnnSourcesRoots();
  if (!(await exists(legacySources))) return;

  for (const source of await readDir(legacySources)) {
    if (!source.isDirectory()) continue;
    const relativeSource = `sources/${source.name}`;
    const target = `${newSources}/${source.name}`;
    let targetReady = false;
    try {
      await mkdir(newSources);
      // Rename a whole source when possible so its partial downloads and state move together.
      if (!(await exists(target)) && (await tryRename(relativeSource))) {
        legacyEntriesBySource.delete(source.name);
        continue;
      }
      await mkdir(target);
      targetReady = true;
    } catch (error) {
      console.warn(`Failed to prepare QNN storage for ${source.path}:`, error);
    }

    const entries = await readDir(source.path);
    const remaining = new Set(entries.map((entry) => entry.name));
    legacyEntriesBySource.set(source.name, remaining);
    if (!targetReady) continue;

    for (const entry of entries) {
      if (!entry.isDirectory() || entry.name.startsWith('.tmp-')) continue;

      const sidecars = modelArtifacts(entry.name)
        .slice(1)
        .filter((name) => remaining.has(name));
      // Interrupted transfers stay together. A ready pack can use its model
      // directory throughout the sidecar moves, even if the process is stopped.
      if (sidecars.length && !(await exists(`${entry.path}/.ready`))) continue;
      if (await exists(`${target}/${entry.name}`)) {
        console.warn(
          `Failed to migrate QNN storage entry ${entry.path}: destination already exists`
        );
        continue;
      }

      for (const name of [...sidecars, entry.name]) {
        if (!(await tryRename(`${relativeSource}/${name}`))) break;
        remaining.delete(name);
      }
    }
  }
}

/** All QNN I/O waits for the same pass. Renamed directories are the durable record. */
export async function ensureQnnStorage(category: ModelCategory): Promise<void> {
  if (category !== ModelCategory.Qnn) return;
  migration ??= migrateQnnStorage().catch((error: unknown) => {
    migration = undefined;
    throw error;
  });
  await migration;
}
