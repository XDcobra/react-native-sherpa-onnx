import {
  createInstanceIdFactory,
  createEngineLifecycle,
} from '../engine/engineLifecycle';
import { createLivePipelineHandle } from '../livePipeline/pipelineHandle';
import { VadErrorCode } from './customConfig';
import { NativeEventEmitter, NativeModules } from 'react-native';
import SherpaOnnx from '../NativeSherpaOnnx';
import { resolveFileSourceForDetect } from '../detect/resolveModelInput';
import { buildVadInitBridgeOptions } from './vadNativeBridge';
import {
  createStreamingPipelineCompletionPromise,
  normalizeErrorBuffer,
  normalizeErrorProvider,
} from '../audiobuffer/streamingPipelineCompletion';
import { pipelineFailureError } from '../audiobuffer/streamingPipelineControl';
import {
  publicLanguageHintsFromNative,
  readPublicLanguageRows,
} from '../model-languages';
import { ModelCategory, type QuantizationPreference } from '../download/types';
import { normalizeQuantization } from '../types/modelDetect';
import {
  createOfflineAudioBufferFromSamples,
  getOfflineAudioBufferSamplesSlice,
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
  resolveOfflineRunAudioBufferId,
} from '../audiobuffer';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import { monoInputError } from '../pipeline/monoInput';
import { getSegments, segmentOfflineBuffer } from '../segment';
import type { SegmentationPolicy } from '../segment/engine-types';
import type { SpeechSegment } from '../segment/segment';
import {
  appendLiveSegment,
  createEmptyOfflineSegmentBuffer,
  createEmptyLiveSegmentBuffer,
  finalizeLiveSegmentBuffer,
  getOfflineSegmentBufferSegments,
  populateOfflineSegmentBufferIfEmpty,
  releasePipelineSegmentBuffer,
  resolvePipelineSegmentBufferId,
} from '../segmentbuffer';
import { validateSegmentationConfig } from '../segment/validation';
import type {
  DetectedModelEntry,
  DetectionSource,
  OrchestrationProgress,
  VadDetectModelResult,
  VadEngine,
  VadInitializeOptions,
  VadLiveProcessInput,
  VadOfflineProcessInput,
  VadOfflineResult,
  VadPipelineHandle,
  VadPipelineStatus,
  VadSummary,
} from './types';
import type { FileSource } from '../fileio/types';
import { isDetectionSource } from './types';
import { sdkError } from '../sdkError';
import { executionProviderOf, providerAttemptsOf } from '../provider';

const nextVadInstanceId = createInstanceIdFactory('vad');
const SEGMENT_PAGE_SIZE = 4096;
/**
 * How long a live VAD handle whose native completion came first waits for the worker's own
 * summary (segmentCount, speechDurationUs) before it settles with the completion's counts.
 */
const VAD_SUMMARY_GRACE_MS = 500;

type OfflineVadNativeSummary = {
  chunksProcessed: number;
  unitsRead: number;
  unitsWritten: number;
  segmentCount: number;
  speechDurationUs: number;
};

interface VadProgressSession {
  emitStep(
    currentSegment: number,
    totalSegments: number,
    currentSegmentDurationUs: number,
    range?: { startUs: number; endUs: number }
  ): void;
}

function createVadProgressSession(
  onProgress: ((progress: OrchestrationProgress) => void) | undefined,
  startedAtMs: number = Date.now()
): VadProgressSession {
  return {
    emitStep(
      currentSegment: number,
      totalSegments: number,
      currentSegmentDurationUs: number,
      range?: { startUs: number; endUs: number }
    ): void {
      if (!onProgress) {
        return;
      }

      const fraction = totalSegments > 0 ? currentSegment / totalSegments : 1;
      onProgress({
        currentSegment,
        totalSegments,
        fraction,
        currentSegmentDurationUs,
        elapsedMs: Date.now() - startedAtMs,
        ...(range
          ? {
              currentSegmentStartUs: range.startUs,
              currentSegmentEndUs: range.endUs,
            }
          : {}),
      });
    },
  };
}

async function collectSpeechSegmentsForOfflineAudio(
  audioInBufferId: string,
  segmentationPolicy: SegmentationPolicy
): Promise<SpeechSegment[]> {
  const segmentRef = await segmentOfflineBuffer(
    audioInBufferId,
    segmentationPolicy
  );

  const speechSegments: SpeechSegment[] = [];
  let startIndex = 0;

  while (true) {
    const page = await getSegments(segmentRef, startIndex, SEGMENT_PAGE_SIZE);
    if (page.length === 0) {
      break;
    }

    for (const segment of page) {
      if (segment.domain === 'speech') {
        speechSegments.push(segment);
      }
    }

    startIndex += page.length;
    if (page.length < SEGMENT_PAGE_SIZE) {
      break;
    }
  }

  return speechSegments;
}

function accumulateVadSummary(
  aggregate: VadSummary,
  chunk: OfflineVadNativeSummary
): void {
  aggregate.chunksProcessed += chunk.chunksProcessed;
  aggregate.unitsRead += chunk.unitsRead;
  aggregate.unitsWritten += chunk.unitsWritten;
  aggregate.segmentCount += chunk.segmentCount;
  aggregate.speechDurationUs += chunk.speechDurationUs;
}

function toStatus(raw: any): VadPipelineStatus {
  return {
    pipelineId: String(raw?.pipelineId ?? ''),
    isRunning: raw?.isRunning === true,
    isFlushing: raw?.isFlushing === true,
    queueDepth:
      typeof raw?.queueDepth === 'number' ? Math.trunc(raw.queueDepth) : 0,
    chunksProcessed:
      typeof raw?.chunksProcessed === 'number'
        ? Math.trunc(raw.chunksProcessed)
        : 0,
    unitsRead:
      typeof raw?.unitsRead === 'number' ? Math.trunc(raw.unitsRead) : 0,
    unitsWritten:
      typeof raw?.unitsWritten === 'number' ? Math.trunc(raw.unitsWritten) : 0,
    error: typeof raw?.error === 'string' ? raw.error : null,
    errorCode:
      typeof raw?.errorCode === 'string' && raw.errorCode.length > 0
        ? raw.errorCode
        : null,
    ...(normalizeErrorProvider(raw?.errorProvider)
      ? { errorProvider: normalizeErrorProvider(raw?.errorProvider) }
      : {}),
    ...(normalizeErrorBuffer(raw?.errorBuffer)
      ? { errorBuffer: normalizeErrorBuffer(raw?.errorBuffer) }
      : {}),
  };
}

function toSummary(raw: any): VadSummary {
  return {
    chunksProcessed:
      typeof raw?.chunksProcessed === 'number'
        ? Math.trunc(raw.chunksProcessed)
        : 0,
    unitsRead:
      typeof raw?.unitsRead === 'number' ? Math.trunc(raw.unitsRead) : 0,
    unitsWritten:
      typeof raw?.unitsWritten === 'number' ? Math.trunc(raw.unitsWritten) : 0,
    segmentCount:
      typeof raw?.segmentCount === 'number' ? Math.trunc(raw.segmentCount) : 0,
    speechDurationUs:
      typeof raw?.speechDurationUs === 'number'
        ? Math.round(raw.speechDurationUs)
        : 0,
  };
}

/**
 * Detect a VAD model layout without loading the engine.
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — malformed `FileSource` or empty `auto.tryOrder`.
 * @throws {Error} `FILEIO_NOT_FOUND` — no matching path or URI exists.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source kind is not valid on this OS.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source could not be opened or resolved to a model path.
 * @throws {Error} `FILEIO_PATH_TRAVERSAL_BLOCKED` — `app`/`pad` path escaped the base dir whitelist.
 */
export async function detectVadModel(
  source: FileSource,
  options?: {
    modelType?: VadInitializeOptions['modelType'];
    assetName?: string;
    quantization?: QuantizationPreference;
  }
): Promise<VadDetectModelResult> {
  const resolved = await resolveFileSourceForDetect(source);
  const optionAssetName = options?.assetName?.trim();
  const assetName =
    optionAssetName && optionAssetName.length > 0
      ? optionAssetName
      : resolved.assetName;
  const raw = await SherpaOnnx.detectVadModel(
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
    domain: ModelCategory.Vad,
    modelType: raw.modelType,
    rawRows: readPublicLanguageRows(raw.languages),
  });
  const quantization = normalizeQuantization(raw.quantization);
  const modelPath =
    raw.paths != null &&
    typeof raw.paths === 'object' &&
    typeof raw.paths.model === 'string' &&
    raw.paths.model.length > 0
      ? raw.paths.model
      : undefined;
  return {
    success: raw.success,
    isStreaming: raw.isStreaming === true,
    ...(err.length > 0 ? { error: err } : {}),
    detectedModels,
    ...(raw.modelType != null && raw.modelType !== ''
      ? { modelType: raw.modelType }
      : {}),
    ...(modelPath != null ? { paths: { model: modelPath } } : {}),
    ...(resolvedLanguages.length > 0 ? { languages: resolvedLanguages } : {}),
    ...(quantization != null ? { quantization } : {}),
    ...(detectionSources.length > 0 ? { detectionSources } : {}),
  };
}

/**
 * Create a VAD engine (offline process + live pipeline). Call `destroy()` when finished.
 * @throws {Error} `VAD_INVALID_ARGUMENT` — an option is not usable (not whole, not finite,
 *   negative, wrong type; unknown modelType; custom init without modelType or paths).
 * @throws {Error} `VAD_INIT_FAILED` — the model could not be found, detected or loaded.
 */
export async function createStreamingVad(
  options: VadInitializeOptions
): Promise<VadEngine> {
  const instanceId = nextVadInstanceId();
  const bridgeOptions = await buildVadInitBridgeOptions(options);
  const vadInit = await SherpaOnnx.initializeVad(instanceId, bridgeOptions);

  const lifecycle = createEngineLifecycle({
    destroyedCode: VadErrorCode.DESTROYED,
    instanceId,
    label: 'VAD engine',
  });
  const ensureUsable = lifecycle.guard;

  const engine: VadEngine = {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(vadInit),
    providerAttempts: providerAttemptsOf(vadInit),
    async process(
      input: VadLiveProcessInput | VadOfflineProcessInput
    ): Promise<VadPipelineHandle | VadOfflineResult> {
      ensureUsable();
      const audioInBufferId = resolveOfflineRunAudioBufferId(input.audioIn);
      const segmentOutBufferId = resolvePipelineSegmentBufferId(
        input.segmentOut
      );

      if (audioInBufferId.startsWith('live_')) {
        return lifecycle.startPipeline<VadPipelineHandle>(
          {
            code: VadErrorCode.PIPELINE_ALREADY_RUNNING,
            label: 'VAD',
            getStatus: async (id) =>
              toStatus(await SherpaOnnx.getVadPipelineStatus(id)),
          },
          async () => {
            const liveOptions = (input as VadLiveProcessInput).options ?? {};
            const started = await SherpaOnnx.startVadPipeline(
              instanceId,
              audioInBufferId,
              segmentOutBufferId,
              liveOptions
            );
            const pipelineId = started.pipelineId;

            const emitter = new NativeEventEmitter(
              NativeModules.SherpaOnnx as any
            );
            const speechStateMin = Math.max(
              0,
              typeof liveOptions.speechStateEventMinIntervalMs === 'number'
                ? Math.trunc(liveOptions.speechStateEventMinIntervalMs)
                : 0
            );
            let lastSpeechEmit = 0;
            let removeVadEvent: (() => void) | null = null;

            let onSpeechStateChanged:
              | VadPipelineHandle['onSpeechStateChanged']
              | undefined;

            // The native end of every streaming pipeline (streamingPipelineCompleted): it settles
            // `completed` when no vadEvent does, after stop(), a replace or a destroy (reason
            // 'stopped'), the same as every other pipeline handle.
            const nativeCompletion =
              createStreamingPipelineCompletionPromise(pipelineId);
            // stop() was called: speech-state and error vadEvents are dropped from then on (the
            // native completion decides how the pipeline ended); the worker's summary is still taken.
            let stopping = false;
            const completed = new Promise<VadSummary>(
              (resolveRaw, rejectRaw) => {
                let settled = false;
                const resolve = (summary: VadSummary) => {
                  if (settled) return;
                  settled = true;
                  resolveRaw(summary);
                };
                const reject = (error: unknown) => {
                  if (settled) return;
                  settled = true;
                  rejectRaw(error);
                };
                // The worker's own summary (vadEvent pipeline.completed, with segmentCount and
                // speechDurationUs). A worker that ends by stop(), a replace or a destroy sends it too,
                // but it can reach JS just after the native completion (the completion watcher sees
                // the worker stop before its thread sent the summary).
                let onSummary: ((summary: VadSummary) => void) | null = null;
                nativeCompletion.then(
                  (completion) => {
                    if (settled) return;
                    const finish = (summary: VadSummary) => {
                      onSummary = null;
                      if (removeVadEvent) removeVadEvent();
                      resolve(summary);
                    };
                    // Wait briefly for the worker's summary; without one (a worker that ended without
                    // it), the counts of the completion, with segmentCount and speechDurationUs 0.
                    const timer = setTimeout(
                      () => finish(toSummary(completion)),
                      VAD_SUMMARY_GRACE_MS
                    );
                    onSummary = (summary) => {
                      clearTimeout(timer);
                      finish(summary);
                    };
                  },
                  (error: unknown) => {
                    if (removeVadEvent) removeVadEvent();
                    reject(error);
                  }
                );
                const sub = emitter.addListener(
                  'vadEvent',
                  (raw: {
                    type?: string;
                    instanceId?: string;
                    pipelineId?: string;
                    ts?: number;
                    isSpeechDetected?: boolean;
                    error?: string;
                    errorCode?: string;
                    errorProvider?: string;
                    summary?: any;
                  }) => {
                    if (!raw || raw.instanceId !== instanceId) return;
                    if (raw.pipelineId !== pipelineId) return;
                    if (raw.type === 'pipeline.completed') {
                      const summary =
                        raw.summary && typeof raw.summary === 'object'
                          ? toSummary(raw.summary)
                          : toSummary(raw);
                      if (onSummary) {
                        // The native completion came first: it waits for this summary.
                        onSummary(summary);
                        return;
                      }
                      if (removeVadEvent) {
                        removeVadEvent();
                      } else {
                        sub.remove();
                      }
                      resolve(summary);
                      return;
                    }
                    // After stop() only the summary counts; the native completion settles the rest.
                    if (stopping) return;
                    if (raw.type === 'pipeline.error') {
                      if (removeVadEvent) {
                        removeVadEvent();
                      } else {
                        sub.remove();
                      }
                      // The same Error as the rejection of the native completion: module code, and
                      // userInfo.provider for a provider failure.
                      reject(
                        pipelineFailureError({
                          pipelineId,
                          reason: 'error',
                          chunksProcessed: 0,
                          unitsRead: 0,
                          unitsWritten: 0,
                          error:
                            typeof raw.error === 'string'
                              ? raw.error
                              : 'Unknown VAD pipeline error',
                          errorCode:
                            typeof raw.errorCode === 'string' &&
                            raw.errorCode.length > 0
                              ? raw.errorCode
                              : 'VAD_INTERNAL_ERROR',
                          errorProvider: normalizeErrorProvider(
                            raw.errorProvider
                          ),
                        })
                      );
                      return;
                    }
                    if (
                      raw.type === 'vad.stateChanged' &&
                      onSpeechStateChanged
                    ) {
                      const now = Date.now();
                      if (
                        speechStateMin > 0 &&
                        now - lastSpeechEmit < speechStateMin
                      ) {
                        return;
                      }
                      lastSpeechEmit = now;
                      onSpeechStateChanged({
                        isSpeechDetected: raw.isSpeechDetected === true,
                        pipelineId,
                        ts: typeof raw.ts === 'number' ? raw.ts : now,
                      });
                    }
                  }
                );
                removeVadEvent = () => {
                  sub.remove();
                  removeVadEvent = null;
                };
              }
            );
            const handle = createLivePipelineHandle<
              VadSummary,
              VadPipelineStatus
            >({
              instanceId,
              pipelineId,
              // Its own completion: the worker's summary, or the native completion.
              completed,
              natives: {
                stop: (id) => SherpaOnnx.stopVadPipeline(id),
                flush: (id) => SherpaOnnx.flushVad(id),
                reset: (id) => SherpaOnnx.resetVad(id),
                getStatus: async (id) =>
                  toStatus(await SherpaOnnx.getVadPipelineStatus(id)),
              },
              // Speech-state and error vadEvents are dropped from now on; `completed` settles from
              // the native streamingPipelineCompleted (reason 'stopped') with the worker's summary.
              // The vadEvent listener stays until the worker's summary arrived (it is removed when
              // `completed` settles): stop() must not drop it.
              beforeStop: () => {
                stopping = true;
              },
            });
            return {
              ...handle,
              get onSpeechStateChanged() {
                return onSpeechStateChanged;
              },
              set onSpeechStateChanged(
                h: VadPipelineHandle['onSpeechStateChanged'] | undefined
              ) {
                onSpeechStateChanged = h;
              },
            };
          }
        );
      }

      const offlineOptions = (input as VadOfflineProcessInput).options ?? {};
      if (
        offlineOptions.onProgress != null &&
        typeof offlineOptions.onProgress !== 'function'
      ) {
        throw sdkError(
          'VAD_INVALID_OPTIONS',
          'options.onProgress must be a function'
        );
      }
      if (
        offlineOptions.onSegment != null &&
        typeof offlineOptions.onSegment !== 'function'
      ) {
        throw sdkError(
          'VAD_INVALID_OPTIONS',
          'options.onSegment must be a function'
        );
      }

      const segmentation = validateSegmentationConfig({
        mode: offlineOptions.segmentation?.mode,
        policy: offlineOptions.segmentation?.policy,
        featureName: 'offline VAD',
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

      const signal = offlineOptions.signal;
      throwIfOrchestrationAborted(signal);

      // Only a buffer that can be read is judged for its channel count: a missing one or one of
      // another kind is answered by the native preflight (VAD_BUFFER_NOT_FOUND / _KIND_MISMATCH).
      const audioInfo = await getPipelineAudioBufferInfo(audioInBufferId).catch(
        () => undefined
      );
      const monoError =
        audioInfo != null
          ? monoInputError(audioInfo, 'offline VAD')
          : undefined;
      if (monoError) {
        throw sdkError('AUDIO_INVALID_ARGUMENT', monoError);
      }

      const nativeOfflineOptions =
        typeof offlineOptions.sourceTag === 'string' &&
        offlineOptions.sourceTag.trim().length > 0
          ? { sourceTag: offlineOptions.sourceTag }
          : {};

      if (segmentation.mode !== 'off') {
        const segmentationPolicy = segmentation.policy;
        if (!segmentationPolicy) {
          throw sdkError(
            'SEGMENTATION_POLICY_INVALID',
            'offline VAD requires segmentation.policy when segmentation.mode=auto'
          );
        }
        const speechSegments = await collectSpeechSegmentsForOfflineAudio(
          audioInBufferId,
          segmentationPolicy
        );
        throwIfOrchestrationAborted(signal);
        const progressSession = createVadProgressSession(
          offlineOptions.onProgress
        );
        const totalSegments = speechSegments.length;
        const onSegment = offlineOptions.onSegment;
        let segmentsWritten = 0;

        const aggregated: VadSummary = {
          chunksProcessed: 0,
          unitsRead: 0,
          unitsWritten: 0,
          segmentCount: 0,
          speechDurationUs: 0,
        };

        const outputIsOffline = segmentOutBufferId.startsWith('seg_off_');
        let stagingLiveBufferId: string | undefined;

        const ensureLiveMergeTarget = async (): Promise<string> => {
          if (!outputIsOffline) {
            return segmentOutBufferId;
          }
          if (stagingLiveBufferId != null) {
            return stagingLiveBufferId;
          }
          const staging = await createEmptyLiveSegmentBuffer({
            sourceAudioBufferId: audioInBufferId,
            spooling: { mode: 'on' },
          });
          stagingLiveBufferId = staging.bufferId;
          return stagingLiveBufferId;
        };

        try {
          for (const [
            segmentIndex,
            speechSegment,
          ] of speechSegments.entries()) {
            throwIfOrchestrationAborted(signal);
            const startSample = Math.max(
              0,
              Math.trunc(speechSegment.startOffset)
            );
            const endSample = Math.max(
              startSample,
              Math.trunc(speechSegment.endOffset)
            );
            const frameCount = endSample - startSample;
            const sampleRate = Math.max(
              1,
              Math.trunc(speechSegment.sampleRate)
            );
            const toUs = (frames: number) =>
              Math.round((frames * 1_000_000) / sampleRate);
            let currentSegmentDurationUs = 0;
            if (
              typeof speechSegment.durationUs === 'number' &&
              Number.isFinite(speechSegment.durationUs)
            ) {
              currentSegmentDurationUs = speechSegment.durationUs;
            } else if (frameCount > 0) {
              currentSegmentDurationUs = toUs(frameCount);
            }
            progressSession.emitStep(
              segmentIndex,
              totalSegments,
              currentSegmentDurationUs,
              {
                startUs: toUs(startSample),
                endUs: toUs(endSample),
              }
            );

            if (frameCount <= 0) {
              continue;
            }

            const sliceSamples = getOfflineAudioBufferSamplesSlice(
              audioInBufferId,
              startSample,
              frameCount
            );

            if (sliceSamples.length <= 0) {
              continue;
            }
            const sliceAudio = createOfflineAudioBufferFromSamples(
              sliceSamples,
              sampleRate,
              { targetSampleRateHz: 0 }
            );

            const sliceSegmentOut = await createEmptyOfflineSegmentBuffer({
              sourceAudioBufferId: sliceAudio.bufferId,
            });

            try {
              const raw = (await SherpaOnnx.runVadOffline(
                instanceId,
                sliceAudio.bufferId,
                sliceSegmentOut.bufferId,
                nativeOfflineOptions
              )) as OfflineVadNativeSummary;

              accumulateVadSummary(aggregated, raw);

              if (raw.segmentCount <= 0) {
                continue;
              }

              const mergeTargetId = await ensureLiveMergeTarget();
              let offset = 0;

              while (offset < raw.segmentCount) {
                const chunk = await getOfflineSegmentBufferSegments(
                  sliceSegmentOut.bufferId,
                  offset,
                  Math.min(SEGMENT_PAGE_SIZE, raw.segmentCount - offset)
                );

                if (chunk.length === 0) {
                  break;
                }

                offset += chunk.length;

                for (const segment of chunk) {
                  if (segment.kind !== 'speech') {
                    continue;
                  }

                  const segmentSampleRate =
                    segment.sampleRate > 0 ? segment.sampleRate : sampleRate;
                  const absStartSample = startSample + segment.startSample;
                  const absEndSample = startSample + segment.endSample;
                  await appendLiveSegment(mergeTargetId, {
                    kind: 'speech',
                    sourceAudioBufferId: audioInBufferId,
                    startSample: absStartSample,
                    endSample: absEndSample,
                    sampleRate: segmentSampleRate,
                    durationUs: segment.durationUs,
                    confidence: segment.confidence,
                    ...(segment.payload != null
                      ? { payload: segment.payload }
                      : {}),
                  });
                  if (onSegment) {
                    const startUs = Math.round(
                      (absStartSample * 1_000_000) / segmentSampleRate
                    );
                    const endUs = Math.round(
                      (absEndSample * 1_000_000) / segmentSampleRate
                    );
                    try {
                      onSegment({
                        segmentIndex: segmentsWritten,
                        startSample: absStartSample,
                        endSample: absEndSample,
                        sampleRate: segmentSampleRate,
                        startUs,
                        endUs,
                        durationUs: endUs - startUs,
                        ...(typeof segment.confidence === 'number'
                          ? { confidence: segment.confidence }
                          : {}),
                      });
                    } catch {
                      // Errors thrown by the callback are ignored.
                    }
                  }
                  segmentsWritten += 1;
                }
              }
            } finally {
              await releasePipelineSegmentBuffer(
                sliceSegmentOut.bufferId
              ).catch(() => undefined);
              await releasePipelineAudioBuffer(sliceAudio.bufferId).catch(
                () => undefined
              );
            }
          }

          if (outputIsOffline && stagingLiveBufferId != null) {
            await finalizeLiveSegmentBuffer(stagingLiveBufferId);
            await populateOfflineSegmentBufferIfEmpty(
              segmentOutBufferId,
              stagingLiveBufferId
            );
          }

          return {
            summary: aggregated,
            segmentBufferId: segmentOutBufferId,
          };
        } finally {
          if (stagingLiveBufferId != null) {
            await releasePipelineSegmentBuffer(stagingLiveBufferId).catch(
              () => undefined
            );
          }
        }
      }

      const result = await SherpaOnnx.runVadOffline(
        instanceId,
        audioInBufferId,
        segmentOutBufferId,
        nativeOfflineOptions
      );
      return {
        summary: toSummary(result),
        segmentBufferId: segmentOutBufferId,
      };
    },
    async isSpeechDetected(): Promise<boolean> {
      ensureUsable();
      return SherpaOnnx.isVadSpeechDetected(instanceId);
    },
    destroy(): Promise<void> {
      return lifecycle.destroyOnce(() => SherpaOnnx.destroyVad(instanceId));
    },
  };
  return engine;
}
