import {
  assertInitBridgeShape,
  ALIGNMENT_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import { sdkError } from '../sdkError';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import { encodeProviderRequest } from '../provider';
import type { AlignmentInitBridgeOptions } from '../NativeSherpaOnnx';
import {
  AlignmentErrorCode,
  resolveAlignmentCustomConfigPaths,
} from './customConfig';
import type { AlignmentAccurateModelConfig } from './types';

export type { AlignmentInitBridgeOptions };

/** The init options the native resolve takes and the name the model profile is derived from. */
export interface AlignmentInitBridge {
  options: AlignmentInitBridgeOptions;
  /** Folder (auto) or file (custom) the pack profile is taken from (romanizer heuristics). */
  profileHint: string;
}

/**
 * Builds the options of `initializeAlignment` for `createAlignment({ model })`: a converter only.
 * The scalar values (`numThreads`, `provider`), the model detection of an auto init (the
 * quantization included) and the custom path validation are the shared native resolve
 * (`ResolveAlignmentInit`), so an alignment engine is checked the same on both platforms.
 * @throws {Error} `ALIGNMENT_MODEL_MISSING` — `modelSource` resolved to an empty directory.
 * @throws {Error} `ALIGNMENT_MODEL_LOAD_FAILED` — the custom `model` path resolved to nothing.
 * @throws {Error} `ALIGNMENT_INVALID_ARGUMENT` — a value has the wrong type, or `provider` is not a valid request.
 */
async function buildAlignmentInitBridgeUnchecked(
  model: AlignmentAccurateModelConfig
): Promise<AlignmentInitBridge> {
  // The provider request is encoded (and so checked) before the model folder is resolved, which
  // may copy the model.
  const scalars: Pick<AlignmentInitBridgeOptions, 'provider' | 'numThreads'> = {
    ...(model.provider !== undefined
      ? { provider: encodeProviderRequest(model.provider) }
      : {}),
    ...(model.numThreads !== undefined ? { numThreads: model.numThreads } : {}),
  };

  if (model.initMode === 'custom') {
    const paths = await resolveAlignmentCustomConfigPaths(
      model.modelType,
      model.customConfig
    );
    const modelPath = paths.model?.trim() ?? '';
    if (!modelPath) {
      throw sdkError(
        AlignmentErrorCode.MODEL_LOAD_FAILED,
        'Custom alignment model path is missing after validation.'
      );
    }
    const vocabPath = paths.vocab?.trim() ?? '';
    const configured = model.customConfig.model;
    const profileHint =
      typeof configured === 'object' &&
      configured != null &&
      'path' in configured
        ? String((configured as { path?: string }).path ?? modelPath)
        : modelPath;
    return {
      options: {
        initMode: 'custom',
        modelType: model.modelType,
        modelPaths: {
          model: modelPath,
          ...(vocabPath ? { vocab: vocabPath } : {}),
        },
        ...scalars,
      },
      profileHint,
    };
  }

  const modelDir = (
    await resolveFileSourceForModelInit(model.modelSource)
  ).trim();
  if (!modelDir) {
    throw sdkError(
      AlignmentErrorCode.MODEL_MISSING,
      'Provide modelSource for accurate alignment.'
    );
  }
  return {
    options: {
      initMode: 'auto',
      modelDir,
      ...(model.quantization !== undefined
        ? { quantization: model.quantization }
        : {}),
      ...scalars,
    },
    profileHint: modelDir,
  };
}

export async function buildAlignmentInitBridgeOptions(
  ...args: Parameters<typeof buildAlignmentInitBridgeUnchecked>
): ReturnType<typeof buildAlignmentInitBridgeUnchecked> {
  const bridge = await buildAlignmentInitBridgeUnchecked(...args);
  assertInitBridgeShape(
    bridge.options,
    ALIGNMENT_INIT_SHAPE,
    AlignmentErrorCode.INVALID_ARGUMENT,
    'alignment init'
  );
  return bridge;
}
