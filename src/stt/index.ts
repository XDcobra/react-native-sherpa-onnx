import { SttErrorCode } from './types';
import SherpaOnnx from '../NativeSherpaOnnx';
import {
  getPipelineAudioBufferInfo,
  resolvePipelineAudioBufferId,
} from '../audiobuffer';
import {
  getOfflineTextBufferTextSlice,
  getPipelineTextBufferInfo,
  liveTextNotifyToTextSegment,
  readLiveTextSegment,
  releasePipelineTextBuffer,
  resolvePipelineTextBufferId,
  subscribeLiveTextBufferEvents,
} from '../textbuffer';
import type {
  OfflineAudioBufferRef,
  OfflineBufferHandle,
  LiveAudioBufferIdSource,
  LiveAudioBufferRef,
} from '../audiobuffer/types';
import type { PipelineAudioBufferIdSource } from '../audiobuffer/types';
import type {
  OfflineTextBufferRef,
  OfflineTextBufferHandle,
  LiveTextBufferIdSource,
  LiveTextBufferRef,
} from '../textbuffer/types';
import type { PipelineTextBufferIdSource } from '../textbuffer/types';
import type {
  SttInitializeOptions,
  SttModelType,
  SttEngine,
  SttLivePipelineOptions,
  SttTranscribeResult,
  SttTranscribeOptions,
  SttRuntimeConfig,
  SttSegmentResult,
} from './types';
import type { QuantizationPreference } from '../download/types';
import { validateSegmentationConfig } from '../segment/validation';
import { validateLiveOfflinePipelineOptions } from '../livePipeline';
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
} from '../audiobuffer/streamingPipelineControl';
import type { SttPipelineHandle } from './streamingTypes';
import type { FileSource } from '../fileio/types';
import { resolveFileSourceForDetect } from '../detect/resolveModelInput';
import {
  publicLanguageHintsFromNative,
  readPublicLanguageRows,
} from '../model-languages';
import { readNonEmptyDetectPathsMap } from '../detect/detectModelOutput';
import { ModelCategory } from '../download/types';
import {
  isDetectionSource,
  normalizeQuantization,
  type DetectionSource,
  type DetectedModelEntry,
  type SttDetectModelResult,
} from '../types/modelDetect';
import { buildSttInitBridgeOptions } from './sttNativeBridge';
import { runOfflineAudioToTextPipeline } from '../pipeline/offlineOrchestrator';
import {
  joinSegmentTokenInfo,
  pickDominantLabels,
} from '../pipeline/segmentTokens';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import { addSegmentLink, createSegmentLinkMap } from '../segment';
import type { TextSegment } from '../segment/segment';
import { setOfflineTextSegments } from '../segment/runtime-state';
import { sdkError } from '../sdkError';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

let sttInstanceCounter = 0;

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

function createSttPipelineHandle(
  instanceId: string,
  pipelineId: string,
  attachedEngineId?: string
): SttPipelineHandle {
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

async function transcribeLiveOverload(
  instanceId: string,
  audioIn: LiveAudioBufferIdSource,
  textOut: LiveTextBufferIdSource,
  options: SttLivePipelineOptions
): Promise<SttPipelineHandle> {
  const { policy } = validateLiveOfflinePipelineOptions({
    featureName: 'live offline STT',
    domain: 'speech',
    segmentation: options.segmentation,
  });

  const audioInId = resolvePipelineAudioBufferId(
    audioIn as PipelineAudioBufferIdSource
  );
  const textOutId = resolvePipelineTextBufferId(
    textOut as PipelineTextBufferIdSource
  );

  const attached = await attachSegmentationEngine(
    audioIn as PipelineAudioBufferIdSource,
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
      'STT_TRANSCRIBE_FAILED',
      'segmentation engine did not produce a segment buffer for speech domain'
    );
  }

  let pipelineId: string;
  try {
    const result = await SherpaOnnx.startSttOfflineLivePipeline(
      instanceId,
      audioInId,
      textOutId,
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

  const handle = createSttPipelineHandle(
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

function normalizeOfflineBufferInput(
  buffer: OfflineAudioBufferRef | OfflineBufferHandle | string
): string {
  const rawId = typeof buffer === 'string' ? buffer : buffer.bufferId;
  return resolvePipelineAudioBufferId(rawId);
}

/**
 * Detect STT model type and structure without initializing the recognizer.
 * Uses the same native file-based detection as createStt. Stateless; no instance required.
 *
 * @param source - FileSource describing where to find the model
 * @param options - Optional quantization/modelType plus optional assetName and debug flag
 * @returns Object with success, detectedModels, modelType, isStreaming, optional languages, quantization, error, and isHardwareSpecificUnsupported
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — malformed `FileSource` or empty `auto.tryOrder`.
 * @throws {Error} `FILEIO_NOT_FOUND` — no matching path or URI exists.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source kind is not valid on this OS.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source could not be opened or resolved to a model path.
 * @throws {Error} `FILEIO_PATH_TRAVERSAL_BLOCKED` — `app`/`pad` path escaped the base dir whitelist.
 * @example
 * ```typescript
 * const result = await detectSttModel({ kind: 'fs', path: '/path/to/sherpa-onnx-whisper-tiny-en' });
 * if (result.success && result.detectedModels.length > 0) {
 *   console.log('Detected type:', result.modelType, 'streaming:', result.isStreaming);
 * }
 * ```
 */
export async function detectSttModel(
  source: FileSource,
  options?: {
    quantization?: QuantizationPreference;
    modelType?: SttModelType;
    assetName?: string;
    debug?: boolean;
  }
): Promise<SttDetectModelResult> {
  const resolved = await resolveFileSourceForDetect(source);
  const optionAssetName = options?.assetName?.trim();
  const assetName =
    optionAssetName && optionAssetName.length > 0
      ? optionAssetName
      : resolved.assetName;
  const raw = await SherpaOnnx.detectSttModel(
    resolved.modelDir,
    assetName,
    options?.modelType ?? null,
    options?.quantization ?? null,
    options?.debug
  );
  const err = typeof raw.error === 'string' ? raw.error.trim() : '';
  const detectedModels: DetectedModelEntry[] = (raw.detectedModels ?? []).map(
    (m) => ({
      type: m.type,
      modelDir: m.modelDir,
    })
  );
  const modelType =
    raw.modelType != null && raw.modelType !== '' ? raw.modelType : undefined;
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
    domain: ModelCategory.Stt,
    modelType,
    rawRows: readPublicLanguageRows(raw.languages),
  });
  const quantization = normalizeQuantization(raw.quantization);

  const isStreaming = raw.isStreaming === true;
  const paths = readNonEmptyDetectPathsMap(raw.paths);

  return {
    success: raw.success,
    isStreaming,
    ...(err.length > 0 ? { error: err } : {}),
    ...(raw.isHardwareSpecificUnsupported === true
      ? { isHardwareSpecificUnsupported: true }
      : {}),
    detectedModels,
    ...(modelType != null ? { modelType } : {}),
    ...(resolvedLanguages.length > 0 ? { languages: resolvedLanguages } : {}),
    ...(quantization != null ? { quantization } : {}),
    ...(detectionSources.length > 0 ? { detectionSources } : {}),
    ...(paths != null ? { paths } : {}),
  };
}

/**
 * Create an STT engine instance. Call destroy() on the returned engine when done to free native resources.
 *
 * @param options - STT initialization options
 * @returns Promise resolving to an SttEngine instance
 * @throws {Error} `STT_INVALID_ARGUMENT` — custom model paths are incomplete or invalid.
 * @throws {Error} Native init failed (`STT initialization failed` / `STT_INIT_FAILED`).
 * @example
 * ```typescript
 * import { createOfflineAudioBufferFromFile } from 'react-native-sherpa-onnx/audiobuffer';
 * import {
 *   createEmptyOfflineTextBuffer,
 *   getOfflineTextBufferTextSlice,
 * } from 'react-native-sherpa-onnx/textbuffer';
 * const stt = await createStt({
 *   modelSource: { kind: 'fs', path: '/path/to/model-dir' },
 *   modelType: 'auto',
 * });
 * const audio = await createOfflineAudioBufferFromFile({
 *   kind: 'fs',
 *   path: '/path/to.wav',
 * });
 * const textOut = await createEmptyOfflineTextBuffer();
 * await stt.transcribe(audio, textOut);
 * const text = await getOfflineTextBufferTextSlice(textOut, 0, 4096);
 * await stt.destroy();
 * ```
 */
/** Duration of an offline audio buffer in µs (from its frames), or undefined when unknown. */
async function readOfflineAudioDurationUs(
  bufferId: string
): Promise<number | undefined> {
  try {
    const info = await getPipelineAudioBufferInfo(bufferId);
    if (info.kind !== 'offlinePcmBuffer' || info.sampleRate <= 0) {
      return undefined;
    }
    return Math.round((info.numSamples * 1_000_000) / info.sampleRate);
  } catch {
    return undefined;
  }
}

async function readOfflineText(bufferId: string): Promise<string> {
  const info = await getPipelineTextBufferInfo(bufferId);
  if (info.kind !== 'offlineTextBuffer' || info.utf16Length <= 0) return '';
  return getOfflineTextBufferTextSlice(bufferId, 0, info.utf16Length);
}

function notifySttSegment(
  onSegment: (segment: SttSegmentResult) => void,
  segment: SttSegmentResult
): void {
  try {
    onSegment(segment);
  } catch {
    // A failing segment callback must not fail or interrupt the run.
  }
}

export async function createStt(
  options: SttInitializeOptions
): Promise<SttEngine> {
  const instanceId = `stt_${++sttInstanceCounter}`;
  const bridgeOptions = await buildSttInitBridgeOptions(options);

  const result = await SherpaOnnx.initializeStt(instanceId, bridgeOptions);

  if (!result.success) {
    const nativeError =
      typeof result.error === 'string' ? result.error.trim() : '';
    const detected = JSON.stringify(result.detectedModels ?? []);
    throw sdkInitError(
      'STT_INIT_FAILED',
      nativeError.length > 0
        ? `STT initialization failed: ${nativeError}`
        : `STT initialization failed: ${detected}`,
      result
    );
  }

  let destroyed = false;

  const guard = () => {
    if (destroyed) {
      throw sdkError(
        'STT_DESTROYED',
        `STT instance ${instanceId} has been destroyed; cannot call methods on it.`
      );
    }
  };

  const engine = {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(result),
    providerAttempts: providerAttemptsOf(result),

    async transcribe(
      buffer:
        | OfflineAudioBufferRef
        | OfflineBufferHandle
        | LiveAudioBufferIdSource
        | string,
      textOut:
        | OfflineTextBufferRef
        | OfflineTextBufferHandle
        | LiveTextBufferIdSource
        | string,
      transcribeOptions?: SttTranscribeOptions | SttLivePipelineOptions
    ): Promise<SttTranscribeResult | SttPipelineHandle> {
      guard();

      const audioIsLive = isLiveAudioSource(buffer);
      const textIsLive = isLiveTextSource(textOut);

      if (audioIsLive || textIsLive) {
        if (!(audioIsLive && textIsLive)) {
          throw sdkError(
            'STT_INVALID_ARGUMENT',
            'transcribe() overload mismatch. Use (OfflineAudio, OfflineText, options?) or (LiveAudio, LiveText, options).'
          );
        }
        return transcribeLiveOverload(
          instanceId,
          buffer,
          textOut,
          transcribeOptions as SttLivePipelineOptions
        );
      }

      // Batch path: narrow options to SttTranscribeOptions
      const batchOptions = transcribeOptions as
        | SttTranscribeOptions
        | undefined;
      const startedAtMs = Date.now();
      const bufferId = normalizeOfflineBufferInput(
        buffer as OfflineAudioBufferRef | OfflineBufferHandle | string
      );
      const textOutBufferId = resolvePipelineTextBufferId(
        typeof textOut === 'string'
          ? textOut
          : String((textOut as OfflineTextBufferRef).bufferId ?? textOut)
      );

      const segmentation = validateSegmentationConfig({
        mode: batchOptions?.segmentation?.mode,
        policy: batchOptions?.segmentation?.policy,
        featureName: 'offline STT',
        domain: 'speech',
        supportsManual: false,
        defaultPolicy: {
          evaluator: 'speech_energy_silence',
          silenceThresholdMs: 500,
          energyThresholdDb: -40,
          minSegmentMs: 1000,
          maxSegmentMs: 120000,
          hangoverMs: 300,
        },
      });

      const segmentationEnabled = segmentation.mode !== 'off';

      if (!segmentationEnabled) {
        throwIfOrchestrationAborted(batchOptions?.signal);
        const onProgress = batchOptions?.onProgress;
        const onSegment = batchOptions?.onSegment;
        const audioDurationUs =
          onProgress || onSegment
            ? await readOfflineAudioDurationUs(bufferId)
            : undefined;
        const progressRange =
          audioDurationUs != null
            ? { currentSegmentStartUs: 0, currentSegmentEndUs: audioDurationUs }
            : {};
        if (onProgress) {
          onProgress({
            currentSegment: 0,
            totalSegments: 1,
            fraction: 0,
            elapsedMs: 0,
            // The one segment is the whole clip: its audio duration.
            currentSegmentDurationUs: audioDurationUs ?? 0,
            ...progressRange,
          });
        }
        await SherpaOnnx.transcribe(instanceId, bufferId, textOutBufferId);
        if (onProgress) {
          onProgress({
            currentSegment: 0,
            totalSegments: 1,
            fraction: 1,
            elapsedMs: Date.now() - startedAtMs,
            currentSegmentDurationUs: audioDurationUs ?? 0,
            ...progressRange,
          });
        }
        if (onSegment) {
          notifySttSegment(onSegment, {
            segmentIndex: 0,
            segmentCount: 1,
            startUs: 0,
            endUs: audioDurationUs ?? 0,
            durationUs: audioDurationUs ?? 0,
            text: await readOfflineText(textOutBufferId),
          });
        }
        return {
          status: 'complete',
          totalSegments: 1,
          completedSegments: 1,
          skippedSegments: [],
          processingTimeMs: Date.now() - startedAtMs,
          linkMap: batchOptions?.linkMap,
        };
      }

      const onSegment = batchOptions?.onSegment;
      // Same index as the text segments written to textOut after the run.
      let finishedSegments = 0;
      const orchestrated = await runOfflineAudioToTextPipeline(
        bufferId,
        async (segIn, segOut) => {
          await SherpaOnnx.transcribe(
            instanceId,
            segIn.bufferId,
            segOut.bufferId
          );
        },
        {
          segmentation: {
            mode: segmentation.mode,
            policy: segmentation.policy,
          },
          errorRecovery: batchOptions?.errorRecovery,
          maxRetriesPerSegment: batchOptions?.maxRetriesPerSegment,
          retryExhaustedFallback: batchOptions?.retryExhaustedFallback,
          onProgress: batchOptions?.onProgress,
          textSkipPlaceholder: batchOptions?.textSkipPlaceholder,
          linkMap: batchOptions?.linkMap,
          signal: batchOptions?.signal,
          ...(onSegment
            ? {
                onSegment: (segment) => {
                  const textIndex = finishedSegments;
                  finishedSegments += 1;
                  notifySttSegment(onSegment, {
                    segmentIndex: segment.segmentIndex,
                    segmentCount: segment.segmentCount,
                    startUs: segment.startUs,
                    endUs: segment.endUs,
                    durationUs: segment.durationUs,
                    text: segment.text,
                    speechSegmentId: segment.speechSegmentId,
                    textSegmentId: `txtseg_${textOutBufferId}_${textIndex}`,
                    ...(segment.tokens ? { tokens: segment.tokens } : {}),
                    ...(segment.timestampsUs
                      ? { timestampsUs: segment.timestampsUs }
                      : {}),
                    ...(segment.durationsUs
                      ? { durationsUs: segment.durationsUs }
                      : {}),
                    ...(segment.lang ? { lang: segment.lang } : {}),
                    ...(segment.emotion ? { emotion: segment.emotion } : {}),
                    ...(segment.event ? { event: segment.event } : {}),
                  });
                },
              }
            : {}),
        }
      );

      if (orchestrated.status === 'failed') {
        const message =
          orchestrated.failedSegment?.error ??
          'STT segmented transcription failed';
        const failedCode = orchestrated.failedSegment?.code;
        // Keep the native rejection code on the thrown error, as a native rejection has it.
        throw sdkError(failedCode ?? SttErrorCode.TRANSCRIBE_FAILED, message);
      }

      let linkMap = batchOptions?.linkMap;
      if (!linkMap?.linkMapId) {
        linkMap = await createSegmentLinkMap({
          audioBufferId: bufferId,
          textBufferId: textOutBufferId,
        });
      }

      // Per-part tokens with whole-input timestamps, in the order of the joined text.
      const joinedTokens = joinSegmentTokenInfo(orchestrated.segmentMappings);
      const tokenOptions =
        joinedTokens.tokens.length > 0
          ? {
              tokens: joinedTokens.tokens,
              ...(joinedTokens.timestampsUs.length > 0
                ? { timestampsUs: joinedTokens.timestampsUs }
                : {}),
              ...(joinedTokens.durationsUs.length > 0
                ? { durationsUs: joinedTokens.durationsUs }
                : {}),
            }
          : {};
      // Whole-result lang / emotion / event: the value covering the most audio.
      const labelOptions = pickDominantLabels(orchestrated.segmentMappings);

      const outputBuffer = orchestrated.outputBuffer;
      let finalText = '';
      if (outputBuffer) {
        try {
          const outInfo = await getPipelineTextBufferInfo(
            outputBuffer.bufferId
          );
          if (outInfo.kind === 'offlineTextBuffer' && outInfo.utf16Length > 0) {
            finalText = await getOfflineTextBufferTextSlice(
              outputBuffer.bufferId,
              0,
              outInfo.utf16Length
            );
          }

          await SherpaOnnx.populateOfflineTextBufferIfEmpty(
            textOutBufferId,
            finalText,
            { ...tokenOptions, ...labelOptions }
          );
        } finally {
          await releasePipelineTextBuffer(outputBuffer.bufferId);
        }
      } else {
        await SherpaOnnx.populateOfflineTextBufferIfEmpty(
          textOutBufferId,
          '',
          {}
        );
      }

      // The joined text holds the placeholder of every skipped segment in
      // speech order; offsets of later parts must count it.
      const placeholderLength = (batchOptions?.textSkipPlaceholder ?? '')
        .length;
      const skippedIndexes = orchestrated.skippedSegments
        .map((s) => s.segmentIndex)
        .sort((a, b) => a - b);
      let skippedCounted = 0;
      let runningOffset = 0;
      const textSegments: TextSegment[] = orchestrated.segmentMappings.map(
        (mapping, index) => {
          while (
            skippedCounted < skippedIndexes.length &&
            skippedIndexes[skippedCounted]! < mapping.segmentIndex
          ) {
            runningOffset += placeholderLength;
            skippedCounted += 1;
          }
          const segmentText = mapping.text;
          const startOffset = runningOffset;
          const endOffset = startOffset + segmentText.length;
          runningOffset = endOffset;
          return {
            segmentId: `txtseg_${textOutBufferId}_${index}`,
            domain: 'text',
            startOffset,
            endOffset,
            reason: 'endpoint',
            source: 'segmentation_engine',
            createdAtMs: Date.now(),
            segmentIndex: index,
            text: segmentText,
            utf16Length: segmentText.length,
            ...(mapping.tokens ? { tokens: mapping.tokens } : {}),
            ...(mapping.timestampsUs
              ? { timestampsUs: mapping.timestampsUs }
              : {}),
            ...(mapping.lang ? { lang: mapping.lang } : {}),
            ...(mapping.emotion ? { emotion: mapping.emotion } : {}),
            ...(mapping.event ? { event: mapping.event } : {}),
          };
        }
      );
      setOfflineTextSegments(textOutBufferId, textSegments);

      for (let i = 0; i < textSegments.length; i += 1) {
        const textSegment = textSegments[i]!;
        const mapping = orchestrated.segmentMappings[i];
        if (!mapping) continue;
        await addSegmentLink(linkMap, {
          textSegmentId: textSegment.segmentId,
          speechSegmentId: mapping.speechSegmentId,
          linkType: 'stt_produced',
        });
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
        linkMap,
      };
    },

    async setConfig(config: SttRuntimeConfig): Promise<void> {
      guard();
      const map: Record<string, string | number> = {};
      if (config.decodingMethod != null)
        map.decodingMethod = config.decodingMethod;
      if (config.maxActivePaths != null)
        map.maxActivePaths = config.maxActivePaths;
      if (config.hotwordsFile != null) map.hotwordsFile = config.hotwordsFile;
      if (config.hotwordsScore != null)
        map.hotwordsScore = config.hotwordsScore;
      if (config.blankPenalty != null) map.blankPenalty = config.blankPenalty;
      if (config.ruleFsts != null) map.ruleFsts = config.ruleFsts;
      if (config.ruleFars != null) map.ruleFars = config.ruleFars;
      return SherpaOnnx.setSttConfig(instanceId, map);
    },

    async destroy(): Promise<void> {
      if (destroyed) return;
      destroyed = true;
      await SherpaOnnx.destroyStt(instanceId);
    },
  };

  return engine as unknown as SttEngine;
}

// Streaming (online) STT
export { createStreamingStt } from './streaming';
export type {
  StreamingSttConcreteModelType,
  StreamingSttModelType,
  StreamingSttEngine,
  StreamingSttInitializeOptions,
  StreamingSttAutoInitializeOptions,
  StreamingSttCustomInitializeOptions,
  SttPipelineHandle,
  SttPipelineOptions,
  EndpointConfig,
  EndpointRule,
} from './streamingTypes';
export { STREAMING_STT_MODEL_TYPES } from './streamingTypes';

// Export types and runtime type list
export type {
  SttInitializeOptions,
  SttAutoInitializeOptions,
  SttCustomInitializeOptions,
  SttConcreteModelType,
  SttInitializeOptionsBase,
  SttModelType,
  SttModelOptions,
  SttQwen3AsrModelOptions,
  SttCohereTranscribeModelOptions,
  SttTranscribeOptions,
  SttTranscribeResult,
  SttSegmentResult,
  SttSegmentationConfig,
  SttRuntimeConfig,
  SttEngine,
  SttInitResult,
  SttErrorCodeValue,
} from './types';
export type {
  SttCustomConfig,
  SttCustomConfigByModelType,
  SttCustomPathKey,
  SttQnnCustomPathKey,
  SttQnnSingleModelCustomConfig,
  SttQnnParaformerCustomConfig,
  SttQnnTransducerCustomConfig,
  SttQnnEncoderDecoderCustomConfig,
  SttTransducerCustomConfig,
  SttWhisperCustomConfig,
} from './customConfig';
export {
  assertSttCustomConfig,
  resolveSttCustomConfigPaths,
} from './customConfig';
export type {
  StreamingSttCustomConfig,
  StreamingSttCustomConfigByModelType,
  StreamingSttCustomPathKey,
  StreamingTransducerCustomConfig,
  StreamingQnnTransducerCustomConfig,
  StreamingParaformerCustomConfig,
  StreamingSingleModelCustomConfig,
} from './streamingCustomConfig';
export {
  assertStreamingSttCustomConfig,
  resolveStreamingSttCustomConfigPaths,
} from './streamingCustomConfig';
export type { SttDetectModelResult } from '../types/modelDetect';
export {
  STT_MODEL_TYPES,
  STT_HOTWORDS_MODEL_TYPES,
  sttSupportsHotwords,
  SttErrorCode,
} from './types';
export {
  OrchestrationErrorCode,
  isOrchestrationCancelledError,
} from '../pipeline/cancellation';
export type { OrchestrationCancelledError } from '../pipeline/cancellation';
export type { OrchestrationProgress } from '../pipeline/offlineOrchestrator';
