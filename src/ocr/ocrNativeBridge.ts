import { sharedInitBridgeFields } from '../nativeBridge/initBridge';
import {
  assertInitBridgeShape,
  OCR_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import { sdkError } from '../sdkError';
import { resolveFileSource } from '../detect/resolveModelInput';
import type { ProviderRequest } from '../provider';
import type { OcrInitBridgeOptions } from '../NativeSherpaOnnx';
import { resolveOcrCustomConfigPaths } from './customConfig';
import { OcrErrorCode } from './types';
import type {
  OcrCustomInitializeOptions,
  OcrDbDetectorOptions,
  OcrInitializeOptions,
  OcrConcreteModelType,
  OcrPaddleocrVlOptions,
  OcrPpocrOptions,
} from './types';

export type { OcrInitBridgeOptions };

/**
 * The model type exactly as given: the native init parses it once (trimmed, case-insensitive,
 * aliases of the model kind table). The checks below compare case-insensitively against the
 * canonical strings the public types list.
 */
function isOcrFamily(modelType: string, family: OcrConcreteModelType): boolean {
  return modelType.trim().toLowerCase() === family;
}

function invalidOcrArg(message: string): never {
  throw sdkError(OcrErrorCode.INVALID_ARGUMENT, message);
}

function appendOcrScalarBridgeFields(
  modelType: string,
  options: {
    provider?: ProviderRequest;
    numThreads?: number;
    maxNewTokens?: number;
    ppocr?: OcrPpocrOptions;
    doctr?: OcrDbDetectorOptions;
    paddleocrVl?: OcrPaddleocrVlOptions;
  }
): Omit<
  OcrInitBridgeOptions,
  'initMode' | 'modelDir' | 'modelPaths' | 'modelType'
> {
  const maxNewTokens = options.maxNewTokens;
  if (maxNewTokens !== undefined) {
    if (!Number.isInteger(maxNewTokens) || maxNewTokens < 0) {
      invalidOcrArg('maxNewTokens must be an integer >= 0');
    }
    if (isOcrFamily(modelType, 'ppocr') || isOcrFamily(modelType, 'doctr')) {
      invalidOcrArg('maxNewTokens is only valid for VLM OCR families');
    }
  }
  const maxPixels = options.paddleocrVl?.maxPixels;
  if (maxPixels !== undefined) {
    if (!Number.isInteger(maxPixels) || maxPixels < 0) {
      invalidOcrArg('paddleocrVl.maxPixels must be an integer >= 0');
    }
    if (
      !isOcrFamily(modelType, 'paddleocr_vl') &&
      modelType.trim().toLowerCase() !== 'auto'
    ) {
      invalidOcrArg('paddleocrVl.maxPixels is only valid for paddleocr_vl');
    }
  }
  const detBoxThresh =
    options.ppocr?.detBoxThresh ?? options.doctr?.detBoxThresh;
  const detBoxScoreThresh =
    options.ppocr?.detBoxScoreThresh ?? options.doctr?.detBoxScoreThresh;
  const detUnclipRatio =
    options.ppocr?.detUnclipRatio ?? options.doctr?.detUnclipRatio;

  return {
    // OCR has no `debug` option: only the thread count and the provider are shared.
    ...sharedInitBridgeFields({
      numThreads: options.numThreads,
      provider: options.provider,
    }),
    ...(options.ppocr?.maxSideLen !== undefined
      ? { maxSideLen: options.ppocr.maxSideLen }
      : {}),
    ...(options.ppocr?.enableOrientationClassifier !== undefined
      ? {
          enableOrientationClassifier:
            options.ppocr.enableOrientationClassifier,
        }
      : {}),
    ...(detBoxThresh !== undefined ? { detBoxThresh } : {}),
    ...(detBoxScoreThresh !== undefined ? { detBoxScoreThresh } : {}),
    ...(detUnclipRatio !== undefined ? { detUnclipRatio } : {}),
    ...(maxNewTokens !== undefined ? { maxNewTokens } : {}),
    ...(maxPixels !== undefined ? { maxPixels } : {}),
  };
}

async function buildOcrInitBridgeOptionsUnchecked(
  options: OcrInitializeOptions
): Promise<OcrInitBridgeOptions> {
  if (options.initMode === 'custom') {
    const customOptions = options as OcrCustomInitializeOptions;
    const modelType = customOptions.modelType;
    const scalarFields = appendOcrScalarBridgeFields(modelType, customOptions);
    const modelPaths = await resolveOcrCustomConfigPaths(
      modelType,
      customOptions.customConfig
    );
    return {
      initMode: 'custom',
      modelType,
      modelPaths,
      ...scalarFields,
    };
  }

  const modelType = options.modelType ?? 'auto';
  const scalarFields = appendOcrScalarBridgeFields(modelType, options);
  const modelDir = await resolveFileSource(options.modelSource, 'dir');
  return {
    initMode: 'auto',
    modelDir,
    modelType,
    ...scalarFields,
    ...(options.quantization !== undefined
      ? { quantization: options.quantization }
      : {}),
  };
}

export async function buildOcrInitBridgeOptions(
  ...args: Parameters<typeof buildOcrInitBridgeOptionsUnchecked>
): ReturnType<typeof buildOcrInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildOcrInitBridgeOptionsUnchecked(...args),
    OCR_INIT_SHAPE,
    'OCR_INVALID_ARGUMENT',
    'OCR init'
  );
}
