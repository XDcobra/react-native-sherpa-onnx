/**
 * Resolve FileSource paths for diarization init bridge options.
 */

import {
  assertInitBridgeShape,
  DIARIZATION_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import { encodeProviderRequest } from '../provider';
import {
  DiarizationErrorCode,
  type DiarizationInitializeOptions,
} from './types';
import { sdkError } from '../sdkError';
import type { DiarizationInitBridgeOptions } from '../NativeSherpaOnnx';
import type { FileSource } from '../fileio/types';
import type { QuantizationPreference } from '../download/types';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import { detectDiarizationModel } from './detectDiarizationModel';
import { detectSpeakerEmbeddingModel } from '../speaker-embedding';

async function resolveModelFilePath(
  what: 'Segmentation' | 'Embedding',
  source: FileSource,
  quantization: QuantizationPreference | undefined,
  detectFn: (
    src: FileSource,
    opts?: { quantization?: QuantizationPreference }
  ) => Promise<{ success: boolean; error?: string; paths?: { model?: string } }>
): Promise<string> {
  const resolved = await resolveFileSourceForModelInit(source);
  if (
    resolved.toLowerCase().endsWith('.onnx') ||
    resolved.toLowerCase().endsWith('.ort')
  ) {
    return resolved;
  }
  // A directory (or a pack) is resolved to its model file by detection. A detection that fails or
  // finds no model file is surfaced as DIARIZATION_DETECT_FAILED, never papered over with the
  // directory path (the native init would then fail with a vaguer error about a missing file).
  let det;
  try {
    det = await detectFn(source, { quantization });
  } catch (cause) {
    throw sdkError(
      DiarizationErrorCode.DETECT_FAILED,
      `${what} model detection failed: ${
        cause instanceof Error ? cause.message : String(cause)
      }`,
      { cause }
    );
  }
  if (!det.success || !det.paths?.model) {
    throw sdkError(
      DiarizationErrorCode.DETECT_FAILED,
      det.error?.trim()
        ? `${what} model detection failed: ${det.error.trim()}`
        : `${what} model detection found no model file`
    );
  }
  return det.paths.model;
}

async function buildDiarizationInitBridgeOptionsUnchecked(
  options: DiarizationInitializeOptions
): Promise<DiarizationInitBridgeOptions> {
  const segmentationModel = await resolveModelFilePath(
    'Segmentation',
    options.segmentation.modelSource,
    options.segmentation.quantization,
    detectDiarizationModel
  );
  const embeddingModel = await resolveModelFilePath(
    'Embedding',
    options.embedding.modelSource,
    options.embedding.quantization,
    detectSpeakerEmbeddingModel
  );

  return {
    segmentationModel,
    embeddingModel,
    ...(options.segmentation.windowShiftRatio !== undefined
      ? { windowShiftRatio: options.segmentation.windowShiftRatio }
      : {}),
    ...(options.clustering?.numClusters !== undefined
      ? { numClusters: options.clustering.numClusters }
      : {}),
    ...(options.clustering?.threshold !== undefined
      ? { threshold: options.clustering.threshold }
      : {}),
    ...(options.clustering?.computeConfidence !== undefined
      ? { computeConfidence: options.clustering.computeConfidence }
      : {}),
    ...(options.minDurationOnMs !== undefined
      ? { minDurationOnMs: options.minDurationOnMs }
      : {}),
    ...(options.minDurationOffMs !== undefined
      ? { minDurationOffMs: options.minDurationOffMs }
      : {}),
    ...(options.clustering?.minActiveRatio !== undefined
      ? { minActiveRatio: options.clustering.minActiveRatio }
      : {}),
    ...(options.numThreads !== undefined
      ? { numThreads: options.numThreads }
      : {}),
    ...(options.provider !== undefined
      ? { provider: encodeProviderRequest(options.provider) }
      : {}),
    ...(options.debug !== undefined ? { debug: options.debug } : {}),
  };
}

export async function buildDiarizationInitBridgeOptions(
  ...args: Parameters<typeof buildDiarizationInitBridgeOptionsUnchecked>
): ReturnType<typeof buildDiarizationInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildDiarizationInitBridgeOptionsUnchecked(...args),
    DIARIZATION_INIT_SHAPE,
    'DIARIZATION_INVALID_ARGUMENT',
    'diarization init'
  );
}
