import SherpaOnnx from '../NativeSherpaOnnx';
import { createStreamingPipelineCompletionPromise } from '../audiobuffer/streamingPipelineCompletion';
import {
  runStreamingPipelineControl,
  runStreamingPipelineFlush,
  runStreamingPipelineStop,
} from '../audiobuffer/streamingPipelineControl';
import { validateLiveOfflinePipelineOptions } from '../livePipeline';
import {
  attachSegmentationEngine,
  detachSegmentationEngine,
  getSegmentationEngineInfo,
} from '../segment';
import {
  createEmptyOfflineTextBuffer,
  getOfflineTextBufferTextSlice,
  getPipelineTextBufferInfo,
  liveTextNotifyToTextSegment,
  readLiveTextSegment,
  releasePipelineTextBuffer,
  resolveOfflineTextBufferId,
  resolvePipelineTextBufferId,
  subscribeLiveTextBufferEvents,
} from '../textbuffer';
import type {
  OfflineTextBufferIdSource,
  OfflineTextBufferRef,
  LiveTextBufferIdSource,
  LiveTextBufferRef,
  PipelineTextBufferIdSource,
} from '../textbuffer/types';
import type {
  PunctuateResult,
  PunctuateOptions,
  PunctuationEngine,
  PunctuationInitializeOptions,
  PunctuationLivePipelineOptions,
} from './types';
import { runPunctuationPipeline } from './orchestrate';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import { resolveTextInputNormalization } from './textInputNormalization';
import type { PunctuationPipelineHandle } from './streamingTypes';
import { buildPunctuationInitBridgeOptions } from './punctuationNativeBridge';
import { sdkError } from '../sdkError';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

let offlinePunctInstanceCounter = 0;

function isLiveTextSource(buffer: unknown): buffer is LiveTextBufferIdSource {
  if (typeof buffer === 'string') return buffer.startsWith('txt_live_');
  if (
    typeof buffer === 'object' &&
    buffer !== null &&
    'info' in buffer &&
    typeof (buffer as LiveTextBufferRef).info === 'object' &&
    (buffer as LiveTextBufferRef).info?.kind === 'liveTextBuffer'
  ) {
    return true;
  }
  return false;
}

function createPunctuationPipelineHandle(
  instanceId: string,
  pipelineId: string,
  attachedEngineId?: string
): PunctuationPipelineHandle {
  const completed = createStreamingPipelineCompletionPromise(pipelineId);

  return {
    instanceId,
    pipelineId,
    completed,
    async stop(): Promise<void> {
      await runStreamingPipelineStop(pipelineId, () =>
        SherpaOnnx.stopStreamingPipeline(pipelineId)
      );
      if (attachedEngineId) {
        await detachSegmentationEngine(attachedEngineId).catch(() => undefined);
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

async function punctuateLiveOverload(
  instanceId: string,
  textIn: LiveTextBufferIdSource,
  textOut: LiveTextBufferIdSource,
  options: PunctuationLivePipelineOptions
): Promise<PunctuationPipelineHandle> {
  const { policy } = validateLiveOfflinePipelineOptions({
    featureName: 'live offline punctuation',
    domain: 'text',
    segmentation: options.segmentation,
  });

  const inId = resolvePipelineTextBufferId(
    textIn as PipelineTextBufferIdSource
  );
  const outId = resolvePipelineTextBufferId(
    textOut as PipelineTextBufferIdSource
  );

  const attached = await attachSegmentationEngine(
    textIn as PipelineTextBufferIdSource,
    { policy }
  );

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
      'PUNCTUATION_FAILED',
      'segmentation engine did not produce a segment buffer for text domain'
    );
  }

  let pipelineId: string;
  try {
    const textInputNormalization = resolveTextInputNormalization(
      'offline',
      options.textInputNormalization
    );
    const result = await SherpaOnnx.startPunctuationOfflineLivePipeline(
      instanceId,
      inId,
      outId,
      {
        attachedSegmentationEngineId: attached.engineId,
        segmentLiveBufferId,
        textInputNormalization,
      }
    );
    pipelineId = result.pipelineId;
  } catch (err) {
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw err;
  }

  const handle = createPunctuationPipelineHandle(
    instanceId,
    pipelineId,
    attached.engineId
  );

  if (options.onSegment) {
    const cb = options.onSegment;
    let previousEndOffset = 0;
    const unsub = subscribeLiveTextBufferEvents(textOut, {
      onSegment: (event) => {
        readLiveTextSegment(event, {
          includeTokens: true,
          includeTimestamps: true,
          includeMeta: true,
        })
          .then((segment) => {
            if (!segment) return;
            const textSeg = liveTextNotifyToTextSegment(
              event,
              segment,
              previousEndOffset
            );
            previousEndOffset = textSeg.endOffset;
            cb(textSeg);
          })
          .catch(() => undefined);
      },
    });
    handle.completed.then(unsub, unsub);
  }

  return handle;
}

/**
 * Create an offline punctuation engine using sherpa-onnx `OfflinePunctuation` (CT-Transformer).
 * Initialization fails deterministically if the model directory is not a valid **offline** CT layout
 * (see native detect with `ct_transformer`).
 * @throws {Error} `PUNCTUATION_INVALID_ARGUMENT` — custom model paths are incomplete or invalid.
 * @throws {Error} Native init failed (`Offline punctuation initialization failed` / `PUNCTUATION_INIT_FAILED`).
 */
export async function createPunctuation(
  options: PunctuationInitializeOptions
): Promise<PunctuationEngine> {
  const instanceId = `punc_off_${++offlinePunctInstanceCounter}`;
  const bridgeOptions = await buildPunctuationInitBridgeOptions(options);

  const init = await SherpaOnnx.initializePunctuation(
    instanceId,
    bridgeOptions
  );

  if (!init.success) {
    const nativeError = typeof init.error === 'string' ? init.error.trim() : '';
    throw sdkInitError(
      'PUNCTUATION_INIT_FAILED',
      nativeError.length > 0
        ? `Offline punctuation initialization failed: ${nativeError}`
        : `Offline punctuation initialization failed for ${instanceId}`,
      init
    );
  }

  let destroyed = false;
  const guard = () => {
    if (destroyed) {
      throw sdkError(
        'PUNCTUATION_DESTROYED',
        `Offline punctuation instance ${instanceId} has been destroyed; cannot call methods on it.`
      );
    }
  };

  const punctuateOffline = async (
    textIn: OfflineTextBufferIdSource,
    textOut: OfflineTextBufferIdSource,
    punctuateOptions?: PunctuateOptions
  ): Promise<PunctuateResult> => {
    guard();
    const inId = resolveOfflineTextBufferId(textIn);
    const outId = resolveOfflineTextBufferId(textOut);
    const mode = punctuateOptions?.segmentation?.mode ?? 'off';
    if (mode !== 'off') {
      const result = await runPunctuationPipeline(
        inId,
        instanceId,
        punctuateOptions
      );
      if (result.outputBuffer) {
        const info = await getPipelineTextBufferInfo(result.outputBuffer);
        if (info.kind !== 'offlineTextBuffer') {
          throw sdkError(
            'PUNCTUATION_INTERNAL_ERROR',
            'segmented punctuation produced a non-offline text output'
          );
        }
        const finalText =
          info.utf16Length > 0
            ? await getOfflineTextBufferTextSlice(
                result.outputBuffer,
                0,
                info.utf16Length
              )
            : '';
        await SherpaOnnx.populateOfflineTextBufferIfEmpty(outId, finalText, {});
        await releasePipelineTextBuffer(result.outputBuffer).catch(
          () => undefined
        );
      }
      return {
        processingTimeMs: result.processingTimeMs,
        status: result.status,
        totalSegments: result.totalSegments,
        completedSegments: result.completedSegments,
        skippedSegments: result.skippedSegments,
        ...(result.failedSegment
          ? { failedSegment: result.failedSegment }
          : {}),
      };
    }
    const textInputNormalization = resolveTextInputNormalization(
      'offline',
      punctuateOptions?.textInputNormalization
    );
    throwIfOrchestrationAborted(punctuateOptions?.signal);
    const raw = await SherpaOnnx.punctuateOfflineTextBuffers(
      instanceId,
      inId,
      outId,
      textInputNormalization
    );
    return { processingTimeMs: raw.processingTimeMs };
  };

  return {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(init),
    providerAttempts: providerAttemptsOf(init),
    punctuate: (async (
      textIn: OfflineTextBufferIdSource | LiveTextBufferIdSource,
      textOut: OfflineTextBufferIdSource | LiveTextBufferIdSource,
      punctuateOptions?: PunctuateOptions | PunctuationLivePipelineOptions
    ): Promise<PunctuateResult | PunctuationPipelineHandle> => {
      guard();

      const inIsLive = isLiveTextSource(textIn);
      const outIsLive = isLiveTextSource(textOut);

      if (inIsLive || outIsLive) {
        if (!(inIsLive && outIsLive)) {
          throw sdkError(
            'PUNCTUATION_INVALID_ARGUMENT',
            'punctuate() overload mismatch. Use (OfflineText, OfflineText, options?) or (LiveText, LiveText, options).'
          );
        }
        return punctuateLiveOverload(
          instanceId,
          textIn,
          textOut,
          punctuateOptions as PunctuationLivePipelineOptions
        );
      }

      return punctuateOffline(
        textIn as OfflineTextBufferIdSource,
        textOut as OfflineTextBufferIdSource,
        punctuateOptions as PunctuateOptions | undefined
      );
    }) as PunctuationEngine['punctuate'],
    async punctuateString(
      plain: string,
      textOut: OfflineTextBufferRef,
      punctuateOptions?: PunctuateOptions
    ): Promise<PunctuateResult> {
      guard();
      const outId = resolveOfflineTextBufferId(textOut);
      const mode = punctuateOptions?.segmentation?.mode ?? 'off';
      if (mode !== 'off') {
        const input = await createEmptyOfflineTextBuffer();
        await SherpaOnnx.populateOfflineTextBufferIfEmpty(
          input.bufferId,
          plain,
          {}
        );
        try {
          return await punctuateOffline(input, outId, punctuateOptions);
        } finally {
          await releasePipelineTextBuffer(input).catch(() => undefined);
        }
      }
      const textInputNormalization = resolveTextInputNormalization(
        'offline',
        punctuateOptions?.textInputNormalization
      );
      const raw = await SherpaOnnx.punctuateOfflineString(
        instanceId,
        plain,
        outId,
        textInputNormalization
      );
      return { processingTimeMs: raw.processingTimeMs };
    },
    async destroy(): Promise<void> {
      if (destroyed) return;
      destroyed = true;
      await SherpaOnnx.destroyPunctuation(instanceId);
    },
  };
}
