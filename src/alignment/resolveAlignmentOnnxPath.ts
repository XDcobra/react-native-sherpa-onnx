import { readFile } from '@dr.pogodin/react-native-fs';
import SherpaOnnx from '../NativeSherpaOnnx';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import { resolveAlignmentCustomConfigPaths } from './customConfig';
import {
  applyVocabRomanizerToProfile,
  resolveAlignmentPackProfile,
  type AlignmentConcreteModelType,
  type AlignmentModelProfile,
} from './modelProfiles';
import {
  inferRomanizerFromVocabTokens,
  tokensFromVocabJson,
} from './romanization';
import type {
  AlignTextToAudioOptionsAccurate,
  AlignmentAccurateModelConfig,
} from './types';
import { sdkError } from '../sdkError';

export interface AlignmentResolvedModelPaths {
  modelPath: string;
  /** Absolute path to vocab.json when detected / provided; empty otherwise. */
  vocabPath: string;
  modelType: AlignmentConcreteModelType;
  profile: AlignmentModelProfile;
  /** Basename / hint used for profile resolution (logging). */
  profileHint: string;
}

async function profileWithVocabRomanizer(
  profileHint: string,
  vocabPath: string
): Promise<AlignmentModelProfile> {
  const base = resolveAlignmentPackProfile(profileHint);
  if (!vocabPath) {
    return base;
  }
  try {
    const rawText = await readFile(vocabPath, 'utf8');
    const parsed: unknown = JSON.parse(rawText);
    const tokens = tokensFromVocabJson(parsed);
    if (!tokens) {
      return base;
    }
    return applyVocabRomanizerToProfile(
      base,
      inferRomanizerFromVocabTokens(tokens)
    );
  } catch {
    // Unreadable / invalid vocab → keep name-based romanizer.
    return base;
  }
}

export async function resolveAlignmentOnnxPath(
  model: AlignmentAccurateModelConfig
): Promise<AlignmentResolvedModelPaths> {
  if (model.initMode === 'custom') {
    const paths = await resolveAlignmentCustomConfigPaths(
      model.modelType,
      model.customConfig
    );
    const onnxPath = paths.model?.trim() ?? '';
    if (!onnxPath) {
      throw sdkError(
        'ALIGNMENT_MODEL_LOAD_FAILED',
        'Custom alignment model path is missing after validation.'
      );
    }
    const vocabPath = paths.vocab?.trim() ?? '';
    const profileHint =
      typeof model.customConfig.model === 'object' &&
      model.customConfig.model != null &&
      'path' in model.customConfig.model
        ? String(
            (model.customConfig.model as { path?: string }).path ?? onnxPath
          )
        : onnxPath;
    const profile = await profileWithVocabRomanizer(profileHint, vocabPath);
    return {
      modelPath: onnxPath,
      vocabPath,
      modelType: model.modelType,
      profile,
      profileHint,
    };
  }

  const modelDir = (
    await resolveFileSourceForModelInit(model.modelSource)
  ).trim();
  if (!modelDir) {
    throw sdkError(
      'ALIGNMENT_MODEL_MISSING',
      'Provide modelSource for accurate alignment.'
    );
  }
  const det = await SherpaOnnx.detectAlignmentModel(
    modelDir,
    'auto',
    model.quantization ?? null
  );
  const onnxPath =
    typeof det.paths?.model === 'string' ? det.paths.model.trim() : '';
  if (!det.success || !onnxPath) {
    const err =
      typeof det.error === 'string' && det.error.trim().length > 0
        ? det.error.trim()
        : 'Alignment model detection failed: no ONNX path.';
    throw sdkError('ALIGNMENT_MODEL_LOAD_FAILED', `${err}`);
  }
  const vocabPath =
    typeof det.paths?.vocab === 'string' ? det.paths.vocab.trim() : '';
  const profileHint = modelDir;
  const profile = await profileWithVocabRomanizer(profileHint, vocabPath);
  return {
    modelPath: onnxPath,
    vocabPath,
    modelType: 'wav2vec2',
    profile,
    profileHint,
  };
}

export function accurateOptionsToModelConfig(
  options: AlignTextToAudioOptionsAccurate
): AlignmentAccurateModelConfig {
  const provider =
    typeof options.provider === 'string' ? options.provider.trim() : '';
  const providerField = provider.length > 0 ? { provider } : {};
  const numThreadsField =
    options.numThreads != null ? { numThreads: options.numThreads } : {};
  if (options.initMode === 'custom') {
    return {
      initMode: 'custom',
      modelType: options.modelType,
      customConfig: options.customConfig,
      ...providerField,
      ...numThreadsField,
    };
  }
  return {
    initMode: 'auto',
    modelSource: options.modelSource,
    ...(options.quantization != null
      ? { quantization: options.quantization }
      : {}),
    ...providerField,
    ...numThreadsField,
  };
}
