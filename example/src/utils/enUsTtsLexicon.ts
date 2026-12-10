import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import { resolveFileSourceForModelInit } from 'react-native-sherpa-onnx/detect';
import { bundledModelFileSource } from 'react-native-sherpa-onnx/utils';
import { readDir } from '@dr.pogodin/react-native-fs';

/** Matches `android/app/src/main/assets/tts/lexicon-en-us.txt` and iOS bundle `tts/lexicon-en-us.txt`. */
const BUNDLED_LEXICON_ASSET = 'tts/lexicon-en-us.txt';

const LEXICON_CAPABLE_TYPES = new Set(['vits', 'matcha', 'kokoro', 'kitten']);

function logFallback(message: string, detail?: Record<string, unknown>): void {
  if (!__DEV__) return;
  if (detail) {
    console.log(`[TtsLexiconFallback] ${message}`, detail);
  } else {
    console.log(`[TtsLexiconFallback] ${message}`);
  }
}

function guessTtsTypeFromModelId(modelId: string): string | null {
  const lower = modelId.toLowerCase();
  if (lower.includes('vits')) return 'vits';
  if (lower.includes('matcha')) return 'matcha';
  if (lower.includes('kokoro')) return 'kokoro';
  if (lower.includes('kitten')) return 'kitten';
  if (lower.includes('piper')) return 'vits';
  return null;
}

function isLexiconFileName(name: string): boolean {
  const lower = name.toLowerCase();
  if (lower === 'lexicon.txt') return true;
  return lower.startsWith('lexicon-') && lower.endsWith('.txt');
}

async function modelDirHasLexicon(modelDir: string): Promise<boolean> {
  try {
    const entries = await readDir(modelDir);
    return entries.some((entry) => isLexiconFileName(entry.name));
  } catch {
    return false;
  }
}

/**
 * The lexicon file of a model folder (`lexicon.txt`, else the first `lexicon-*.txt`) as a
 * {@link FileSource}, or `undefined` when the folder has none or cannot be listed. Custom
 * init does not detect lexicons itself, so a folder's own lexicon is passed explicitly.
 */
export async function findModelFolderLexicon(
  source: FileSource
): Promise<FileSource | undefined> {
  if (source.kind === 'contentUri' || source.kind === 'securityScoped') {
    return undefined;
  }
  try {
    const modelDir = (await resolveFileSourceForModelInit(source)).replace(
      /\/+$/,
      ''
    );
    const names = (await readDir(modelDir))
      .filter((entry) => entry.isFile() && isLexiconFileName(entry.name))
      .map((entry) => entry.name)
      .sort((a, b) =>
        a.toLowerCase() === 'lexicon.txt'
          ? -1
          : b.toLowerCase() === 'lexicon.txt'
          ? 1
          : a.localeCompare(b)
      );
    return names[0]
      ? { kind: 'fs', path: `${modelDir}/${names[0]}` }
      : undefined;
  } catch {
    return undefined;
  }
}

export function shouldEnsureEnUsTtsLexicon(
  modelId: string,
  detectedModelType?: string | null
): boolean {
  if (
    detectedModelType != null &&
    LEXICON_CAPABLE_TYPES.has(detectedModelType)
  ) {
    return true;
  }
  const fromId = guessTtsTypeFromModelId(modelId);
  return fromId != null && LEXICON_CAPABLE_TYPES.has(fromId);
}

function fileSourcePathHint(source: FileSource): string {
  if (source.kind === 'fs') {
    return source.path;
  }
  if (source.kind === 'app' || source.kind === 'pad') {
    return source.path;
  }
  return '';
}

/**
 * The app-bundled en-US lexicon as a {@link FileSource}, for the SDK's `lexicon` init
 * option. The app bundle is read-only on a device, so the file is passed by reference and
 * never copied into the model folder.
 */
export function bundledEnUsTtsLexicon(): FileSource {
  return bundledModelFileSource(BUNDLED_LEXICON_ASSET);
}

/**
 * Piper / English VITS packs often omit a lexicon (espeak-ng-data is ignored by the SDK).
 * Returns the bundled en-US lexicon to pass as the `lexicon` init option when the model
 * folder has none, otherwise `undefined` (the option would replace the model's own lexicon
 * files). Call before `createTts` for lexicon-capable TTS folders.
 */
export async function resolveEnUsTtsLexiconOption(
  source: FileSource,
  modelId?: string,
  detectedModelType?: string | null
): Promise<FileSource | undefined> {
  const hint = (modelId ?? fileSourcePathHint(source)).trim();
  if (!shouldEnsureEnUsTtsLexicon(hint, detectedModelType)) {
    logFallback('skip: model kind does not need en-US lexicon fallback', {
      modelId: hint,
      detectedModelType: detectedModelType ?? null,
    });
    return undefined;
  }
  if (source.kind === 'contentUri' || source.kind === 'securityScoped') {
    logFallback('skip: cannot inspect source kind for a lexicon', {
      kind: source.kind,
    });
    return undefined;
  }
  try {
    const modelDir = (await resolveFileSourceForModelInit(source)).replace(
      /\/+$/,
      ''
    );
    if (await modelDirHasLexicon(modelDir)) {
      logFallback('skip: model dir already has lexicon', { modelDir });
      return undefined;
    }
    logFallback('passing bundled lexicon-en-us.txt as lexicon option', {
      modelDir,
    });
    return bundledEnUsTtsLexicon();
  } catch (e) {
    logFallback('prepare failed', {
      error: e instanceof Error ? e.message : String(e),
    });
    console.warn(
      '[TtsLexiconFallback] Lexicon prepare failed:',
      e instanceof Error ? e.message : e
    );
    return undefined;
  }
}
