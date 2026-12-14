import { sdkError } from '../sdkError';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import { encodeProviderRequest, type ProviderRequest } from '../provider';
import type { OcrInitBridgeOptions } from '../NativeSherpaOnnx';
import { resolveOcrCustomConfigPaths } from './customConfig';
import { OcrErrorCode } from './types';
import type {
  OcrCustomInitializeOptions,
  OcrDbDetectorOptions,
  OcrInitializeOptions,
  OcrModelType,
  OcrPaddleocrVlOptions,
  OcrPpocrOptions,
} from './types';

export type { OcrInitBridgeOptions };

const OCR_MODEL_TYPE_ALIASES: Readonly<Record<string, OcrModelType>> = {
  'docvlm': 'doc_vlm',
  'doc-vlm': 'doc_vlm',
  'granite-docling': 'doc_vlm',
  'docling': 'doc_vlm',
  'nemotron-parse': 'nemotron_parse',
  'paddleocr-vl': 'paddleocr_vl',
};

function canonicalOcrModelType(raw: string): string {
  return OCR_MODEL_TYPE_ALIASES[raw] ?? raw;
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
    if (modelType === 'ppocr' || modelType === 'doctr') {
      invalidOcrArg('maxNewTokens is only valid for VLM OCR families');
    }
  }
  const maxPixels = options.paddleocrVl?.maxPixels;
  if (maxPixels !== undefined) {
    if (!Number.isInteger(maxPixels) || maxPixels < 0) {
      invalidOcrArg('paddleocrVl.maxPixels must be an integer >= 0');
    }
    if (modelType !== 'paddleocr_vl' && modelType !== 'auto') {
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
    ...(options.numThreads !== undefined
      ? { numThreads: options.numThreads }
      : {}),
    ...(options.provider !== undefined
      ? { provider: encodeProviderRequest(options.provider) }
      : {}),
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

export async function buildOcrInitBridgeOptions(
  options: OcrInitializeOptions
): Promise<OcrInitBridgeOptions> {
  if (options.initMode === 'custom') {
    const customOptions = options as OcrCustomInitializeOptions;
    const modelType = canonicalOcrModelType(
      customOptions.modelType
    ) as OcrCustomInitializeOptions['modelType'];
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

  const modelType = canonicalOcrModelType(options.modelType ?? 'auto');
  const scalarFields = appendOcrScalarBridgeFields(modelType, options);
  const modelDir = await resolveFileSourceForModelInit(options.modelSource);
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
