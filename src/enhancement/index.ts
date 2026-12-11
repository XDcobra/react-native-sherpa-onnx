import SherpaOnnx from '../NativeSherpaOnnx';
import type { FileSource } from '../fileio/types';
import { resolveFileSourceForDetect } from '../detect/resolveModelInput';
import {
  publicLanguageHintsFromNative,
  readPublicLanguageRows,
} from '../model-languages';
import { ModelCategory, type QuantizationPreference } from '../download/types';
import { normalizeQuantization } from '../types/modelDetect';
import {
  isDetectionSource,
  resolveEnhancementEngineModelType,
  voiceSampleFromInitOptions,
} from './types';
import {
  liveAudioNotifyToSpeechSegment,
  releasePipelineAudioBuffer,
  resolvePipelineAudioBufferId,
  subscribeLiveAudioBufferEvents,
} from '../audiobuffer';
import type {
  DetectedModelEntry,
  DetectionSource,
  EnhancementDetectModelResult,
  EnhancementEngine,
  EnhancementInitializeOptions,
  EnhancementEngineForInit,
  EnhanceOptions,
  EnhancementResult,
} from './types';
import type {
  OfflineAudioBufferIdSource,
  LiveAudioBufferIdSource,
  LiveAudioBufferRef,
} from '../audiobuffer/types';
import { runOfflineEnhancementPipeline } from './orchestrate';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import { validateLiveOfflinePipelineOptions } from '../livePipeline';
import type { EnhancementLivePipelineOptions } from './types';
import type { EnhancementPipelineHandle } from './streamingTypes';
import {
  attachSegmentationEngine,
  detachSegmentationEngine,
  getSegmentationEngineInfo,
} from '../segment';
import { createStreamingPipelineCompletionPromise } from '../audiobuffer/streamingPipelineCompletion';
import {
  runStreamingPipelineControl,
  runStreamingPipelineFlush,
  runStreamingPipelineStop,
  markPipelineCompletionHandled,
} from '../audiobuffer/streamingPipelineControl';
import { applyVoiceSampleAfterCreate } from './applyVoiceSampleAfterCreate';
import { buildEnhancementInitBridgeOptions } from './enhancementNativeBridge';
import { sdkError } from '../sdkError';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

let enhancementInstanceCounter = 0;

function isLiveAudioSource(buffer: unknown): buffer is LiveAudioBufferIdSource {
  if (typeof buffer === 'string') return buffer.startsWith('live_');
  if (
    typeof buffer === 'object' &&
    buffer !== null &&
    'info' in buffer &&
    typeof (buffer as LiveAudioBufferRef).info === 'object' &&
    (buffer as LiveAudioBufferRef).info?.kind === 'livePcmBuffer'
  ) {
    return true;
  }
  return false;
}

function createEnhancementPipelineHandle(
  instanceId: string,
  pipelineId: string,
  attachedEngineId?: string
): EnhancementPipelineHandle {
  let detached = false;
  const detachIfNeeded = async () => {
    if (!attachedEngineId || detached) return;
    detached = true;
    try {
      await detachSegmentationEngine(attachedEngineId, {
        flushFinal: true,
      });
    } catch {
      // Best effort: segmentation detach must not mask pipeline shutdown.
    }
  };

  const completed = markPipelineCompletionHandled(
    createStreamingPipelineCompletionPromise(pipelineId).finally(detachIfNeeded)
  );

  return {
    instanceId,
    pipelineId,
    completed,
    async stop(): Promise<void> {
      try {
        await runStreamingPipelineStop(pipelineId, () =>
          SherpaOnnx.stopStreamingPipeline(pipelineId)
        );
      } finally {
        await detachIfNeeded();
      }
    },
    async flush(): Promise<void> {
      await runStreamingPipelineFlush(pipelineId, () =>
        SherpaOnnx.flushStreamingPipeline(pipelineId)
      );
    },
    async reset(): Promise<void> {
      await runStreamingPipelineControl(pipelineId, () =>
        SherpaOnnx.resetStreamingPipeline(pipelineId)
      );
    },
    async getStatus() {
      return SherpaOnnx.getStreamingPipelineStatus(pipelineId);
    },
  };
}

async function enhanceLiveOverload(
  instanceId: string,
  audioIn: LiveAudioBufferIdSource,
  audioOut: LiveAudioBufferIdSource,
  options: EnhancementLivePipelineOptions
): Promise<EnhancementPipelineHandle> {
  const { policy } = validateLiveOfflinePipelineOptions({
    featureName: 'live offline enhancement',
    domain: 'speech',
    supportedEvaluators: ['continuous_frames'],
    segmentation: options.segmentation,
  });

  const inId = resolvePipelineAudioBufferId(audioIn);
  const outId = resolvePipelineAudioBufferId(audioOut);

  const attached = await attachSegmentationEngine(audioIn, { policy });
  let engineInfo: Awaited<ReturnType<typeof getSegmentationEngineInfo>>;
  try {
    engineInfo = await getSegmentationEngineInfo(attached.engineId);
  } catch (err) {
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw err;
  }

  const segmentLiveBufferId = engineInfo.segmentBufferId;
  if (!segmentLiveBufferId) {
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw sdkError(
      'ENHANCEMENT_FAILED',
      'segmentation engine did not produce a segment buffer for speech domain'
    );
  }

  let pipelineId: string;
  try {
    const result = await SherpaOnnx.startEnhancementOfflineLivePipeline(
      instanceId,
      inId,
      outId,
      {
        attachedSegmentationEngineId: attached.engineId,
        segmentLiveBufferId,
      }
    );
    pipelineId = result.pipelineId;
  } catch (err) {
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw err;
  }

  const handle = createEnhancementPipelineHandle(
    instanceId,
    pipelineId,
    attached.engineId
  );

  if (options.onSegment) {
    const cb = options.onSegment;
    const unsub = subscribeLiveAudioBufferEvents(outId, {
      onSegment: (event) => cb(liveAudioNotifyToSpeechSegment(event)),
    });
    handle.completed.then(unsub, unsub);
  }

  return handle;
}

/**
 * Detect an enhancement model layout without loading the engine.
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — malformed `FileSource` or empty `auto.tryOrder`.
 * @throws {Error} `FILEIO_NOT_FOUND` — no matching path or URI exists.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source kind is not valid on this OS.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source could not be opened or resolved to a model path.
 * @throws {Error} `FILEIO_PATH_TRAVERSAL_BLOCKED` — `app`/`pad` path escaped the base dir whitelist.
 */
export async function detectEnhancementModel(
  source: FileSource,
  options?: {
    modelType?: EnhancementInitializeOptions['modelType'];
    assetName?: string;
    quantization?: QuantizationPreference;
  }
): Promise<EnhancementDetectModelResult> {
  const resolved = await resolveFileSourceForDetect(source);
  const optionAssetName = options?.assetName?.trim();
  const assetName =
    optionAssetName && optionAssetName.length > 0
      ? optionAssetName
      : resolved.assetName;
  const raw = await SherpaOnnx.detectEnhancementModel(
    resolved.modelDir,
    assetName,
    options?.modelType ?? null,
    options?.quantization ?? null
  );
  const err = typeof raw.error === 'string' ? raw.error.trim() : '';
  const detectedModels: DetectedModelEntry[] = (raw.detectedModels ?? []).map(
    (m) => ({
      type: m.type,
      modelDir: m.modelDir,
    })
  );
  const detectionSources: DetectionSource[] = [];
  const rawSources = raw.detectionSources;
  if (Array.isArray(rawSources)) {
    for (const s of rawSources) {
      if (typeof s === 'string' && isDetectionSource(s)) {
        detectionSources.push(s);
      }
    }
  }
  const resolvedLanguages = publicLanguageHintsFromNative({
    domain: ModelCategory.Enhancement,
    modelType: raw.modelType,
    rawRows: readPublicLanguageRows(raw.languages),
  });
  const quantization = normalizeQuantization(raw.quantization);
  const paths: {
    model?: string;
    enrollModel?: string;
    chunkModel?: string;
  } = {};
  const rawPaths = raw.paths;
  if (rawPaths != null) {
    const modelFilePath =
      typeof rawPaths.model === 'string' ? rawPaths.model.trim() : '';
    const enrollModel =
      typeof rawPaths.enrollModel === 'string'
        ? rawPaths.enrollModel.trim()
        : '';
    const chunkModel =
      typeof rawPaths.chunkModel === 'string' ? rawPaths.chunkModel.trim() : '';
    if (modelFilePath.length > 0) paths.model = modelFilePath;
    if (enrollModel.length > 0) paths.enrollModel = enrollModel;
    if (chunkModel.length > 0) paths.chunkModel = chunkModel;
  }
  const isStreaming = raw.isStreaming === true;
  return {
    success: raw.success,
    isStreaming,
    ...(err.length > 0 ? { error: err } : {}),
    detectedModels,
    ...(raw.modelType != null && raw.modelType !== ''
      ? { modelType: raw.modelType }
      : {}),
    ...(resolvedLanguages.length > 0 ? { languages: resolvedLanguages } : {}),
    ...(quantization != null ? { quantization } : {}),
    ...(detectionSources.length > 0 ? { detectionSources } : {}),
    ...(Object.keys(paths).length > 0 ? { paths } : {}),
  };
}

/**
 * Create an offline speech-enhancement engine. Call `destroy()` when finished.
 * Optional `voiceSample` is applied after Create via `setVoiceSample` when
 * `modelType` is `'voxlock'`. Failure unloads the instance and rethrows.
 * Returns `EnhancementEngineOf<T>` when `modelType` is a concrete family.
 * @throws {Error} `ENHANCEMENT_INVALID_ARGUMENT` — custom model paths are incomplete or invalid, or `voiceSample` is too short.
 * @throws {Error} Native init failed (`Enhancement initialization failed` / `ENHANCEMENT_INIT_FAILED`).
 */
export async function createEnhancement<O extends EnhancementInitializeOptions>(
  options: O
): Promise<EnhancementEngineForInit<O>> {
  const instanceId = `enhancement_${++enhancementInstanceCounter}`;
  const bridgeOptions = await buildEnhancementInitBridgeOptions(options);
  const init = await SherpaOnnx.initializeEnhancement(
    instanceId,
    bridgeOptions
  );

  if (!init.success) {
    const nativeError = typeof init.error === 'string' ? init.error.trim() : '';
    throw sdkInitError(
      'ENHANCEMENT_INIT_FAILED',
      nativeError.length > 0
        ? `Enhancement initialization failed: ${nativeError}`
        : `Enhancement initialization failed for ${instanceId}`,
      init
    );
  }

  await applyVoiceSampleAfterCreate({
    instanceId,
    voiceSample: voiceSampleFromInitOptions(options),
    unload: () => SherpaOnnx.destroyEnhancement(instanceId),
  });

  const modelType = resolveEnhancementEngineModelType(options, init.modelType);

  let destroyed = false;
  const guard = () => {
    if (destroyed) {
      throw sdkError(
        'ENHANCEMENT_DESTROYED',
        `Enhancement instance ${instanceId} has been destroyed; cannot call methods on it.`
      );
    }
  };

  return {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(init),
    providerAttempts: providerAttemptsOf(init),
    get modelType() {
      return modelType;
    },
    enhance: (async (
      audioIn: OfflineAudioBufferIdSource | LiveAudioBufferIdSource,
      audioOut: OfflineAudioBufferIdSource | LiveAudioBufferIdSource,
      enhanceOptions?: EnhanceOptions | EnhancementLivePipelineOptions
    ): Promise<EnhancementResult | EnhancementPipelineHandle> => {
      guard();

      const inIsLive = isLiveAudioSource(audioIn);
      const outIsLive = isLiveAudioSource(audioOut);

      if (inIsLive || outIsLive) {
        if (!(inIsLive && outIsLive)) {
          throw sdkError(
            'ENHANCEMENT_INVALID_ARGUMENT',
            'enhance() overload mismatch. Use (OfflineAudio, OfflineAudio, options?) or (LiveAudio, LiveAudio, options).'
          );
        }
        return enhanceLiveOverload(
          instanceId,
          audioIn as LiveAudioBufferIdSource,
          audioOut as LiveAudioBufferIdSource,
          enhanceOptions as EnhancementLivePipelineOptions
        );
      }

      const startedAtMs = Date.now();
      const inId = resolvePipelineAudioBufferId(
        audioIn as OfflineAudioBufferIdSource
      );
      const outId = resolvePipelineAudioBufferId(
        audioOut as OfflineAudioBufferIdSource
      );

      const segmentationMode = enhanceOptions?.segmentation?.mode ?? 'off';
      if (segmentationMode === 'off') {
        throwIfOrchestrationAborted(
          (enhanceOptions as EnhanceOptions | undefined)?.signal
        );
        await SherpaOnnx.enhanceOfflineAudioBuffers(instanceId, inId, outId);
        return {
          status: 'complete',
          totalSegments: 1,
          completedSegments: 1,
          skippedSegments: [],
          processingTimeMs: Date.now() - startedAtMs,
        };
      }

      const orchestrated = await runOfflineEnhancementPipeline(
        inId,
        instanceId,
        enhanceOptions ?? {}
      );

      const outputBuffer = orchestrated.outputBuffer;
      if (outputBuffer) {
        try {
          await SherpaOnnx.populateOfflineAudioBufferIfEmpty(
            outId,
            outputBuffer.bufferId,
            undefined
          );
        } finally {
          // Source may already be consumed by populate; release is best-effort cleanup.
          await releasePipelineAudioBuffer(outputBuffer.bufferId).catch(
            () => undefined
          );
        }
      }

      return {
        status: orchestrated.status,
        totalSegments: orchestrated.totalSegments,
        completedSegments: orchestrated.completedSegments,
        skippedSegments: orchestrated.skippedSegments,
        ...(orchestrated.failedSegment
          ? { failedSegment: orchestrated.failedSegment }
          : {}),
        processingTimeMs: orchestrated.processingTimeMs,
        timeline: orchestrated.timeline,
      };
    }) as EnhancementEngine['enhance'],
    async getSampleRate(): Promise<number> {
      guard();
      return SherpaOnnx.getEnhancementSampleRate(instanceId);
    },
    ...(modelType === 'voxlock'
      ? {
          async setVoiceSample(
            buffer: OfflineAudioBufferIdSource
          ): Promise<void> {
            guard();
            const bufferId = resolvePipelineAudioBufferId(buffer);
            await SherpaOnnx.enhancementSetVoiceSample(instanceId, bufferId);
          },
        }
      : {}),
    async destroy(): Promise<void> {
      if (destroyed) return;
      destroyed = true;
      await SherpaOnnx.destroyEnhancement(instanceId);
    },
  } as EnhancementEngineForInit<O>;
}

export { createStreamingEnhancement } from './streaming';
export type {
  StreamingEnhancementEngine,
  StreamingEnhancementEngineOf,
  StreamingEnhancementEngineForInit,
  StreamingEnhancementEnhanceOptions,
  EnhancementPipelineHandle,
} from './streamingTypes';

export type {
  EnhancementModelType,
  EnhancementConcreteModelType,
  EnhancementInitializeOptionsShared,
  EnhancementAutoInitializeOptions,
  EnhancementAutoInitializeOptionsAuto,
  EnhancementAutoInitializeOptionsGtcrn,
  EnhancementAutoInitializeOptionsDpdfnet,
  EnhancementAutoInitializeOptionsVoxlock,
  EnhancementCustomInitializeOptions,
  EnhancementInitializeOptions,
  EnhancementDetectModelResult,
  EnhancementEngine,
  EnhancementEngineOf,
  EnhancementEngineForInit,
  EnhanceOptions,
  EnhancementResult,
  EnhanceSegmentationConfig,
} from './types';
export {
  assertEnhancementCustomConfig,
  resolveEnhancementCustomConfigPaths,
  EnhancementErrorCode,
  type EnhancementCustomConfig,
  type EnhancementCustomConfigByModelType,
  type EnhancementCustomPathKey,
  type GtcrnDpdfnetCustomConfig,
  type VoxLockCustomConfig,
} from './customConfig';
export {
  ENHANCEMENT_MODEL_TYPES,
  isEnhancementConcreteModelType,
  isEnhancementModelType,
} from './types';
export {
  OrchestrationErrorCode,
  isOrchestrationCancelledError,
} from '../pipeline/cancellation';
export type { OrchestrationCancelledError } from '../pipeline/cancellation';
export type { OrchestrationProgress } from '../pipeline/offlineOrchestrator';
