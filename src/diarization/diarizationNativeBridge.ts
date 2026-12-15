/**
 * Resolve FileSource paths for diarization init bridge options.
 */

import {
  assertInitBridgeShape,
  DIARIZATION_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import { encodeProviderRequest } from '../provider';
import type { DiarizationInitializeOptions } from './types';
import type { DiarizationInitBridgeOptions } from '../NativeSherpaOnnx';
import type { FileSource } from '../fileio/types';
import type { QuantizationPreference } from '../download/types';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import { detectDiarizationModel } from './detectDiarizationModel';
import { detectSpeakerEmbeddingModel } from '../speaker-embedding';

async function resolveModelFilePath(
  source: FileSource,
  quantization: QuantizationPreference | undefined,
  detectFn: (
    src: FileSource,
    opts?: { quantization?: QuantizationPreference }
  ) => Promise<{ success: boolean; paths?: { model?: string } }>
): Promise<string> {
  const resolved = await resolveFileSourceForModelInit(source);
  if (
    resolved.toLowerCase().endsWith('.onnx') ||
    resolved.toLowerCase().endsWith('.ort')
  ) {
    return resolved;
  }
  try {
    const det = await detectFn(source, { quantization });
    if (det.success && det.paths?.model) {
      return det.paths.model;
    }
  } catch {
    // fallback to resolved path
  }
  return resolved;
}

async function buildDiarizationInitBridgeOptionsUnchecked(
  options: DiarizationInitializeOptions
): Promise<DiarizationInitBridgeOptions> {
  const segmentationModel = await resolveModelFilePath(
    options.segmentation.modelSource,
    options.segmentation.quantization,
    detectDiarizationModel
  );
  const embeddingModel = await resolveModelFilePath(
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
