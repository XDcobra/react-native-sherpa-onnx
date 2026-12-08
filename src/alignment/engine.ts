import SherpaOnnx, {
  type AlignmentInitBridgeOptions,
} from '../NativeSherpaOnnx';
import type { FileSource } from '../fileio/types';
import { assertAlignmentCustomConfig } from './customConfig';
import { runAlignTextToAudio } from './alignTextToAudio';
import {
  resolveAlignmentOnnxPath,
  type AlignmentResolvedModelPaths,
} from './resolveAlignmentOnnxPath';
import type {
  AlignTextToAudioFn,
  AlignTextToAudioOptions,
  AlignTextToAudioWriteResult,
  AlignmentAccurateModelConfig,
  AlignmentErrorCode,
} from './types';
import {
  encodeProviderRequest,
  executionProviderOf,
  providerAttemptsOf,
  type ExecutionProvider,
  type ProviderAttempt,
} from '../provider';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import type { OfflineSegmentBufferIdSource } from '../segmentbuffer/types';
import type { OfflineTextBufferIdSource } from '../textbuffer/types';
import { sdkError } from '../sdkError';

type AlignmentEngineError = Error & { code: AlignmentErrorCode };

const MODES = new Set(['proportional', 'estimated', 'accurate', 'vad']);
const GRANULARITIES = new Set(['sentence', 'word', 'character']);

function createAlignmentError(
  code: AlignmentErrorCode,
  message: string
): AlignmentEngineError {
  const error = new Error(`${code}: ${message}`) as AlignmentEngineError;
  error.code = code;
  return error;
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value != null;
}

function isFileSource(value: unknown): value is FileSource {
  if (!isRecord(value)) {
    return false;
  }
  const kind = value.kind;
  if (kind === 'fs') {
    return typeof value.path === 'string' && value.path.trim().length > 0;
  }
  if (kind === 'app') {
    return (
      typeof value.base === 'string' &&
      typeof value.path === 'string' &&
      value.path.trim().length > 0
    );
  }
  if (kind === 'contentUri' || kind === 'securityScoped') {
    return typeof value.uri === 'string' && value.uri.trim().length > 0;
  }
  if (kind === 'pad') {
    return (
      typeof value.packName === 'string' &&
      value.packName.trim().length > 0 &&
      typeof value.path === 'string' &&
      value.path.trim().length > 0
    );
  }
  return false;
}

function validateGranularity(
  mode: string,
  granularity: unknown
): asserts granularity is AlignTextToAudioOptions['granularity'] {
  if (granularity == null) {
    return;
  }
  if (typeof granularity !== 'string' || !GRANULARITIES.has(granularity)) {
    throw createAlignmentError(
      'ALIGNMENT_GRANULARITY_INVALID',
      `Unsupported granularity: ${String(granularity)}`
    );
  }
  if (granularity === 'character' && mode !== 'accurate') {
    throw createAlignmentError(
      'ALIGNMENT_GRANULARITY_INVALID',
      "Character granularity is only supported for mode='accurate'."
    );
  }
}

/**
 * Validates `createAlignment({ model })`. The model is the engine's for its whole life, so it is
 * checked once here, before anything is loaded.
 */
function validateModelOptions(
  model: unknown
): asserts model is AlignmentAccurateModelConfig {
  if (!isRecord(model)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'options.model must be an object when provided.'
    );
  }
  if (model.initMode === 'custom') {
    if (model.modelType !== 'wav2vec2') {
      throw createAlignmentError(
        'ALIGNMENT_MODEL_PATH_INVALID',
        "Custom alignment model requires modelType: 'wav2vec2'."
      );
    }
    if (!isRecord(model.customConfig)) {
      throw createAlignmentError(
        'ALIGNMENT_MODEL_PATH_INVALID',
        'Custom alignment model requires customConfig with model: FileSource.'
      );
    }
    try {
      assertAlignmentCustomConfig(model.customConfig);
    } catch (error) {
      throw createAlignmentError(
        'ALIGNMENT_MODEL_PATH_INVALID',
        error instanceof Error ? error.message : String(error)
      );
    }
  } else if (!isFileSource(model.modelSource)) {
    throw createAlignmentError(
      'ALIGNMENT_MODEL_PATH_INVALID',
      'The alignment model requires modelSource: FileSource.'
    );
  }

  if (model.numThreads !== undefined) {
    const n = model.numThreads;
    if (
      typeof n !== 'number' ||
      !Number.isFinite(n) ||
      !Number.isInteger(n) ||
      n < 1
    ) {
      throw createAlignmentError(
        'ALIGNMENT_OPTIONS_INVALID',
        'numThreads must be an integer >= 1.'
      );
    }
  }
}

function validateAccurateOptions(options: Record<string, unknown>): void {
  const segmentation = options.segmentation;
  if (segmentation == null) {
    return;
  }
  if (!isRecord(segmentation)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'options.segmentation must be an object when provided.'
    );
  }

  if (segmentation.mode === 'off') {
    return;
  }
  if (segmentation.mode === 'manual') {
    throw sdkError(
      'SEGMENTATION_POLICY_INVALID',
      'alignment does not support segmentation.mode=manual'
    );
  }
  if (segmentation.mode !== 'auto') {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'accurate segmentation mode must be either off or auto.'
    );
  }

  const granularity = options.granularity;
  if (granularity === 'character') {
    throw createAlignmentError(
      'ALIGNMENT_GRANULARITY_INVALID',
      'Character granularity is not supported when accurate segmentation mode is auto.'
    );
  }

  if (segmentation.anchorSegmentBuffer == null) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'accurate segmentation mode=auto requires segmentation.anchorSegmentBuffer.'
    );
  }

  if (segmentation.mappingStrategy === 'asr_mediated') {
    const asr = segmentation.asr;
    if (!isRecord(asr) || asr.hypothesisTextBuffer == null) {
      throw createAlignmentError(
        'ALIGNMENT_ASR_HYPOTHESIS_MISSING',
        'mappingStrategy=asr_mediated requires segmentation.asr.hypothesisTextBuffer.'
      );
    }
    return;
  }

  if (segmentation.mappingStrategy === 'chunked_forced_ctc') {
    if (segmentation.asr != null) {
      throw createAlignmentError(
        'ALIGNMENT_OPTIONS_INVALID',
        'mappingStrategy=chunked_forced_ctc does not accept segmentation.asr.'
      );
    }
    return;
  }

  throw createAlignmentError(
    'ALIGNMENT_OPTIONS_INVALID',
    'segmentation.mappingStrategy must be asr_mediated or chunked_forced_ctc.'
  );
}

function validateEstimatedOptions(options: Record<string, unknown>): void {
  if (!isRecord(options.chunks)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'mode=estimated requires options.chunks.'
    );
  }
  if (!Array.isArray(options.chunks.segmentSampleCounts)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'mode=estimated requires chunks.segmentSampleCounts[].'
    );
  }
}

function validateVadOptions(options: Record<string, unknown>): void {
  const segmentation = options.segmentation;
  if (!isRecord(segmentation)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'mode=vad requires options.segmentation.'
    );
  }
  if (segmentation.source !== 'vad' || segmentation.segmentBuffer == null) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'mode=vad requires segmentation.source="vad" and segmentation.segmentBuffer.'
    );
  }
}

function validateAlignTextToAudioOptions(
  options: unknown
): asserts options is AlignTextToAudioOptions {
  if (!isRecord(options)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'options must be an object.'
    );
  }

  const mode = options.mode;
  if (typeof mode !== 'string' || !MODES.has(mode)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      `Unsupported alignment mode: ${String(mode)}`
    );
  }

  if (
    options.onProgress !== undefined &&
    typeof options.onProgress !== 'function'
  ) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'options.onProgress must be a function when provided.'
    );
  }

  validateGranularity(mode, options.granularity);

  if (mode === 'proportional') {
    if (options.segmentation != null) {
      const segMode = (options.segmentation as any).mode;
      if (segMode === 'manual') {
        throw sdkError(
          'SEGMENTATION_POLICY_INVALID',
          'alignment does not support segmentation.mode=manual'
        );
      }
      throw createAlignmentError(
        'ALIGNMENT_OPTIONS_INVALID',
        'mode=proportional does not accept segmentation.'
      );
    }
    return;
  }

  if (mode === 'estimated') {
    if (options.segmentation != null) {
      const segMode = (options.segmentation as any).mode;
      if (segMode === 'manual') {
        throw sdkError(
          'SEGMENTATION_POLICY_INVALID',
          'alignment does not support segmentation.mode=manual'
        );
      }
      throw createAlignmentError(
        'ALIGNMENT_OPTIONS_INVALID',
        'mode=estimated does not accept segmentation.'
      );
    }
    validateEstimatedOptions(options);
    return;
  }

  if (mode === 'accurate') {
    validateAccurateOptions(options);
    return;
  }

  if (mode === 'vad') {
    if (options.granularity === 'character') {
      throw createAlignmentError(
        'ALIGNMENT_GRANULARITY_INVALID',
        'mode=vad supports sentence or word granularity only.'
      );
    }
    validateVadOptions(options);
  }
}

export interface AlignmentEngineOptions {
  /**
   * The alignment model for `mode: 'accurate'`. The engine loads it once, here, and keeps it
   * until `destroy()`: the init cost and the init errors belong to `createAlignment`, every
   * `accurate` call reuses the loaded model. Without it the engine serves `proportional`,
   * `estimated` and `vad`; an `accurate` call then throws `ALIGNMENT_MODEL_MISSING`.
   */
  model?: AlignmentAccurateModelConfig;
}

export interface AlignmentEngine {
  /** Native id of this engine. */
  readonly instanceId: string;
  /**
   * Provider of the attempt that created the model, as a bare name; see `ExecutionProvider`.
   * Absent when the engine has no model.
   */
  readonly executionProvider?: ExecutionProvider;
  /**
   * Every attempt that created the model, in order; see `ProviderRequest`. Empty when the
   * engine has no model.
   */
  readonly providerAttempts: readonly ProviderAttempt[];
  alignTextToAudio: AlignTextToAudioFn;
  /**
   * Frees the model. The `alignTextToAudio` calls of this engine that are running (a
   * `segmentation.mode: 'auto'` run included, all of its anchors) finish first and the promise
   * resolves after the model is freed; calls made after `destroy()` throw `ALIGNMENT_DESTROYED`.
   * Calling it again returns the same promise.
   */
  destroy(): Promise<void>;
}

// Engine ids are unique per JS context: the counter starts again at 1 after a reload, and the
// token keeps a native engine that outlived the old context from ever sharing an id with a new one.
const alignmentContextToken = `${Date.now().toString(36)}${Math.random()
  .toString(36)
  .slice(2, 8)}`;
let alignmentInstanceCounter = 0;

/**
 * Creates an alignment engine, with its own model when `options.model` is given. A model that
 * cannot be loaded rejects here, like the other engines: `ALIGNMENT_PROVIDER_FAILED` (every
 * attempt failed and the last one was not cpu; `error.userInfo` `{ provider, phase: 'init',
 * attempts }`), `ALIGNMENT_INIT_FAILED` (`error.userInfo.attempts`) or `ALIGNMENT_OUT_OF_MEMORY`
 * (`error.userInfo.attempts`).
 * @throws {Error} `ALIGNMENT_OPTIONS_INVALID` — `options` or `model.numThreads` is malformed.
 * @throws {Error} `ALIGNMENT_MODEL_PATH_INVALID` — `model.modelSource` or `model.customConfig` is invalid.
 * @throws {Error} `ALIGNMENT_MODEL_MISSING` — `model.modelSource` resolved to an empty directory.
 * @throws {Error} `ALIGNMENT_MODEL_LOAD_FAILED` — the model folder holds no usable alignment model.
 * @throws {Error} `ALIGNMENT_PROVIDER_FAILED` — see above.
 * @throws {Error} `ALIGNMENT_INIT_FAILED` — the model could not be created.
 * @throws {Error} `ALIGNMENT_OUT_OF_MEMORY` — the process ran out of memory creating the model.
 */
export async function createAlignment(
  engineOptions?: AlignmentEngineOptions
): Promise<AlignmentEngine> {
  if (engineOptions != null && !isRecord(engineOptions)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'createAlignment options must be an object.'
    );
  }
  const modelConfig = engineOptions?.model;
  let resolved: AlignmentResolvedModelPaths | undefined;
  // Everything that can be checked without touching the files is checked before model detection
  // (which may copy the model).
  let encodedProvider: string | undefined;
  if (modelConfig !== undefined) {
    validateModelOptions(modelConfig);
    if (modelConfig.provider !== undefined) {
      encodedProvider = encodeProviderRequest(modelConfig.provider);
    }
    resolved = await resolveAlignmentOnnxPath(modelConfig);
  }

  const instanceId = `alignment_${alignmentContextToken}_${++alignmentInstanceCounter}`;
  const bridgeOptions: AlignmentInitBridgeOptions = {
    ...(resolved ? { modelPath: resolved.modelPath } : {}),
    ...(resolved && resolved.vocabPath.length > 0
      ? { vocabPath: resolved.vocabPath }
      : {}),
    ...(encodedProvider !== undefined ? { provider: encodedProvider } : {}),
    ...(modelConfig?.numThreads !== undefined
      ? { numThreads: modelConfig.numThreads }
      : {}),
  };
  const initResult = await SherpaOnnx.initializeAlignment(
    instanceId,
    bridgeOptions
  );

  let destroyed = false;
  let destroyPromise: Promise<void> | undefined;
  // The runs of this engine that have started: destroy() waits for them, so a run with several
  // native calls (segmentation.mode 'auto': one per anchor) is never cut off between two of them.
  const running = new Set<Promise<unknown>>();

  const guardNotDestroyed = () => {
    if (destroyed) {
      throw createAlignmentError(
        'ALIGNMENT_DESTROYED',
        'AlignmentEngine has been destroyed and cannot be reused.'
      );
    }
  };

  const alignTextToAudio: AlignTextToAudioFn = async (
    textIn: OfflineTextBufferIdSource,
    audioIn: OfflineAudioBufferIdSource,
    segmentOut: OfflineSegmentBufferIdSource,
    options: AlignTextToAudioOptions
  ): Promise<AlignTextToAudioWriteResult> => {
    guardNotDestroyed();
    validateAlignTextToAudioOptions(options);
    if (options.mode === 'accurate' && resolved === undefined) {
      throw createAlignmentError(
        'ALIGNMENT_MODEL_MISSING',
        "mode='accurate' needs the engine's model: pass createAlignment({ model })."
      );
    }

    const run = runAlignTextToAudio(
      { instanceId, profile: resolved?.profile },
      textIn,
      audioIn,
      segmentOut,
      options
    );
    running.add(run);
    try {
      return await run;
    } finally {
      running.delete(run);
    }
  };

  return {
    instanceId,
    ...(resolved ? { executionProvider: executionProviderOf(initResult) } : {}),
    providerAttempts: resolved ? providerAttemptsOf(initResult) : [],
    alignTextToAudio,
    destroy(): Promise<void> {
      if (destroyPromise === undefined) {
        // New calls reject from here on; the runs that started finish, then the model is freed.
        destroyed = true;
        destroyPromise = (async () => {
          await Promise.allSettled([...running]);
          try {
            await SherpaOnnx.destroyAlignment(instanceId);
          } catch (error) {
            // A failed free can be retried: the next destroy() asks the native side again.
            destroyPromise = undefined;
            throw error;
          }
        })();
      }
      return destroyPromise;
    },
  };
}
