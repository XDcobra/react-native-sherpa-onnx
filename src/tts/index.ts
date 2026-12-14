import { TtsErrorCode } from './customConfig';
import SherpaOnnx from '../NativeSherpaOnnx';
import {
  isTtsModelType,
  type TtsInitializeOptions,
  type TtsModelType,
  type TtsUpdateOptions,
  type TtsSynthesisOptions,
  type TtsSynthesisResult,
  type TtsTimeline,
  type TtsModelInfo,
  type TtsEngine,
  type TtsPipelineHandle,
  type TtsLivePipelineOptions,
} from './types';
import {
  isDetectionSource,
  normalizeQuantization,
  type DetectionSource,
  type TtsDetectModelResult,
  type TtsLexiconLanguage,
  type DetectedModelEntry,
} from '../types/modelDetect';
import type { FileSource } from '../fileio/types';
import type { QuantizationPreference } from '../download/types';
import { resolveFileSourceForDetect } from '../detect/resolveModelInput';
import {
  buildTtsInitBridgeOptions,
  expandTtsUpdateOptions,
  flattenTtsModelOptionsForNative,
  toNativeSynthesisOptions,
} from './ttsNativeBridge';
import { assertNumStepsOptions } from './numStepsPolicy';
import {
  publicLanguageHintsFromNative,
  readPublicLanguageRows,
} from '../model-languages';
import { readNonEmptyDetectPathsMap } from '../detect/detectModelOutput';
import { ModelCategory } from '../download/types';
import {
  getPipelineAudioBufferInfo,
  liveAudioNotifyToSpeechSegment,
  releasePipelineAudioBuffer,
  resolvePipelineAudioBufferId,
  subscribeLiveAudioBufferEvents,
} from '../audiobuffer';
import {
  getPipelineTextBufferInfo,
  resolvePipelineTextBufferId,
} from '../textbuffer';
import { addSegmentLink, createSegmentLinkMap } from '../segment';
import { validateSegmentationConfig } from '../segment/validation';
import type {
  OfflineAudioBufferRef,
  OfflineBufferHandle,
  LiveAudioBufferIdSource,
  LiveAudioBufferRef,
} from '../audiobuffer/types';
import type {
  OfflineTextBufferRef,
  OfflineTextBufferHandle,
  LiveTextBufferIdSource,
  LiveTextBufferRef,
} from '../textbuffer/types';
import { runOfflineTtsPipeline } from './orchestrate';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import {
  createTtsProgressEmitter,
  synthesizeTtsWithProgress,
} from './synthesizeWithProgress';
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
import { sdkError } from '../sdkError';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

let ttsInstanceCounter = 0;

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

function createTtsPipelineHandle(
  instanceId: string,
  pipelineId: string,
  attachedEngineId?: string
): TtsPipelineHandle {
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

function toNativeOfflineLivePipelineOptions(
  options: TtsLivePipelineOptions
): Record<string, unknown> {
  const out: Record<string, unknown> = {};
  if (options.sid !== undefined) out.sid = options.sid;
  if (options.speed !== undefined) out.speed = options.speed;
  if (options.silenceScale !== undefined) {
    out.silenceScale = options.silenceScale;
  }
  if (options.numSteps !== undefined) out.numSteps = options.numSteps;
  if (options.phonemeCodepoints != null) {
    out.phonemeCodepoints = options.phonemeCodepoints;
  }
  if (options.tokens != null) {
    out.tokens = options.tokens;
  }
  if (options.lang !== undefined && options.lang.length > 0) {
    out.lang = options.lang;
  }
  if (options.voiceClone != null) {
    const vc = options.voiceClone;
    out.referenceAudioBufferId = resolvePipelineAudioBufferId(
      vc.referenceAudio
    );
    if (vc.kind === 'zipvoice') {
      const referenceText = vc.referenceText?.trim() ?? '';
      if (referenceText.length === 0) {
        throw sdkError(
          TtsErrorCode.INVALID_ARGUMENT,
          '[TTS] Zipvoice voice cloning requires a non-empty referenceText in voiceClone options.'
        );
      }
      out.referenceText = referenceText;
    } else if (vc.referenceText !== undefined) {
      out.referenceText = vc.referenceText.trim();
    }
  }
  return out;
}

const warnedNoFrontendModelDirs = new Set<string>();

/** Dev-only hint, once per model folder and process. */
function warnNoTextFrontendOnce(instanceId: string, modelDir: string): void {
  if (typeof __DEV__ === 'undefined' || !__DEV__) return;
  if (warnedNoFrontendModelDirs.has(modelDir)) return;
  warnedNoFrontendModelDirs.add(modelDir);
  console.warn(
    `[TTS] ${instanceId}: the model has no text frontend (no lexicon loaded), so plain-text synthesis will fail with TTS_LEXICON_MISSING. Pass the lexicon init option, or synthesize with tokens or phonemeCodepoints.`
  );
}

/**
 * Plain text needs a text frontend. When the engine reports `acceptsText: false`
 * and the call carries neither `tokens` nor `phonemeCodepoints`, every word
 * would be dropped, so the call rejects up front with `TTS_LEXICON_MISSING`
 * (the same code the native generate path uses).
 */
function assertAcceptsTextOrTokens(
  acceptsText: boolean,
  options: Pick<TtsSynthesisOptions, 'tokens' | 'phonemeCodepoints'> | undefined
): void {
  if (acceptsText) return;
  if ((options?.tokens?.length ?? 0) > 0) return;
  if ((options?.phonemeCodepoints?.length ?? 0) > 0) return;
  throw sdkError(
    'TTS_LEXICON_MISSING',
    'No lexicon is loaded, so the words of the text cannot be turned into tokens. Pass a lexicon at init (option lexicon), or synthesize with tokens or phonemeCodepoints.'
  );
}

async function isOfflineTextBufferEmpty(textIn: unknown): Promise<boolean> {
  try {
    const info = await getPipelineTextBufferInfo(
      resolvePipelineTextBufferId(
        textIn as OfflineTextBufferRef | OfflineTextBufferHandle
      )
    );
    return info.kind === 'offlineTextBuffer' && info.utf16Length === 0;
  } catch {
    return false;
  }
}

async function synthesizeLiveOverload(
  instanceId: string,
  textIn: LiveTextBufferIdSource,
  audioOut: LiveAudioBufferIdSource,
  options: TtsLivePipelineOptions,
  effectiveModelType: TtsModelType | undefined,
  acceptsText: boolean
): Promise<TtsPipelineHandle> {
  assertNumStepsOptions(effectiveModelType, options);
  assertAcceptsTextOrTokens(acceptsText, options);
  const { policy } = validateLiveOfflinePipelineOptions({
    featureName: 'live offline TTS',
    domain: 'text',
    segmentation: options.segmentation,
  });

  const inId = resolvePipelineTextBufferId(textIn);
  const outId = resolvePipelineAudioBufferId(audioOut);

  const attached = await attachSegmentationEngine(textIn, { policy });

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
  // Speech-domain segmentation mirrors commits into a dedicated seg_live_* buffer.
  // Text-domain engines (text_synthetic_auto, etc.) commit segments on the live
  // txt_live_* buffer itself; native attach does not allocate seg_live_* for text.
  // Offline live TTS drains committed segments via the text-buffer cursor only.
  if (!segmentLiveBufferId && engineInfo.domain !== 'text') {
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw sdkError(
      'TTS_INTERNAL_ERROR',
      'segmentation engine did not produce a segment buffer for speech domain'
    );
  }

  let pipelineId: string;
  try {
    const result = await SherpaOnnx.startTtsOfflineLivePipeline(
      instanceId,
      inId,
      outId,
      {
        attachedSegmentationEngineId: attached.engineId,
        ...(segmentLiveBufferId ? { segmentLiveBufferId } : {}),
        ...toNativeOfflineLivePipelineOptions(options),
      }
    );
    pipelineId = result.pipelineId;
  } catch (err) {
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw err;
  }

  const handle = createTtsPipelineHandle(
    instanceId,
    pipelineId,
    attached.engineId
  );

  if (options.onSegment) {
    const cb = options.onSegment;
    const unsub = subscribeLiveAudioBufferEvents(audioOut, {
      onSegment: (event) => {
        cb(liveAudioNotifyToSpeechSegment(event));
      },
    });
    handle.completed.then(unsub, unsub);
  }

  return handle;
}

/**
 * Detect TTS model type and structure without initializing the engine.
 * Uses the same native file-based detection as createTts. Stateless; no instance required.
 * Lexicon files: `lexiconLanguages` (`{ id, path }` from `lexicon.txt` / `lexicon-*.txt`) — use with
 * init `lexiconLanguageId` on vits/matcha/kokoro/kitten/zipvoice (re-init to change). A lexicon
 * from anywhere else (for example a downloaded one) goes through the init option `lexicon`.
 * Catalog hints: `languages` — UI/download metadata only, not an engine switch.
 * Runtime language: `tts.synthesize({ lang })` — effective for kokoro and supertonic only; see
 * `supportsSynthesisLang` in `./languagePolicy`.
 *
 * @param source - FileSource describing where to find the model
 * @param options - Optional modelType (default: 'auto')
 * @returns Object with success, detectedModels, modelType, isStreaming (always true for TTS),
 * optional error, lexiconLanguages, languages, quantization, sizeTier, numSpeakers
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — malformed `FileSource` or empty `auto.tryOrder`.
 * @throws {Error} `FILEIO_NOT_FOUND` — no matching path or URI exists.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source kind is not valid on this OS.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source could not be opened or resolved to a model path.
 * @throws {Error} `FILEIO_PATH_TRAVERSAL_BLOCKED` — `app`/`pad` path escaped the base dir whitelist.
 * @example
 * ```typescript
 * const result = await detectTtsModel({ kind: 'fs', path: '/path/to/vits-piper-en' });
 * if (result.success) console.log('Detected type:', result.modelType, result.detectedModels);
 * if (result.lexiconLanguages?.length) {
 *   // Lexicon bundles: pass id to createTts({ lexiconLanguageId: 'zh' })
 * }
 * ```
 */

/** Timeline of a whole-text synthesis (`segmentation.mode: 'off'`). */
async function wholeTextTimeline(
  textBufferId: string,
  audioBufferId: string
): Promise<TtsTimeline> {
  const [text, audio] = await Promise.all([
    getPipelineTextBufferInfo(textBufferId),
    getPipelineAudioBufferInfo(audioBufferId),
  ]);
  const utf16End =
    (text as { utf16Length?: number }).utf16Length != null
      ? (text as { utf16Length: number }).utf16Length
      : 0;
  const isPcm = audio.kind === 'offlinePcmBuffer';
  return {
    sampleRate: isPcm ? audio.sampleRate : 0,
    exact: true,
    segments: [
      {
        utf16Start: 0,
        utf16End,
        startSample: 0,
        numSamples: isPcm ? audio.numSamples : 0,
        skipped: false,
      },
    ],
  };
}

export async function detectTtsModel(
  source: FileSource,
  options?: { modelType?: TtsModelType; quantization?: QuantizationPreference }
): Promise<TtsDetectModelResult> {
  const resolved = await resolveFileSourceForDetect(source);
  const raw = await SherpaOnnx.detectTtsModel(
    resolved.modelDir,
    resolved.assetName,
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
  const modelType =
    typeof raw.modelType === 'string' && isTtsModelType(raw.modelType)
      ? raw.modelType
      : undefined;
  const modelKey =
    resolved.assetName?.trim() ||
    resolved.modelDir
      .replace(/[/\\]+$/, '')
      .split(/[/\\]/)
      .pop() ||
    undefined;
  const resolvedLanguages = publicLanguageHintsFromNative({
    domain: ModelCategory.Tts,
    modelType,
    modelKey,
    rawRows: readPublicLanguageRows(raw.languages),
  });
  const quantization = normalizeQuantization(raw.quantization);
  const sizeTier =
    typeof raw.sizeTier === 'string' && raw.sizeTier.length > 0
      ? raw.sizeTier
      : undefined;
  const lexiconLanguages: TtsLexiconLanguage[] = [];
  const rawLex = raw.lexiconLanguages;
  if (Array.isArray(rawLex)) {
    for (const entry of rawLex) {
      if (
        entry != null &&
        typeof entry === 'object' &&
        typeof (entry as { id?: unknown }).id === 'string' &&
        typeof (entry as { path?: unknown }).path === 'string'
      ) {
        lexiconLanguages.push({
          id: (entry as { id: string }).id,
          path: (entry as { path: string }).path,
        });
      }
    }
  }
  const paths = readNonEmptyDetectPathsMap(raw.paths);
  const numSpeakers =
    typeof raw.numSpeakers === 'number' &&
    Number.isInteger(raw.numSpeakers) &&
    raw.numSpeakers >= 0
      ? raw.numSpeakers
      : undefined;
  return {
    success: raw.success,
    isStreaming: true,
    ...(err.length > 0 ? { error: err } : {}),
    detectedModels,
    ...(modelType != null ? { modelType } : {}),
    ...(lexiconLanguages.length > 0 ? { lexiconLanguages } : {}),
    ...(resolvedLanguages.length > 0 ? { languages: resolvedLanguages } : {}),
    ...(quantization != null ? { quantization } : {}),
    ...(sizeTier != null ? { sizeTier } : {}),
    ...(numSpeakers != null ? { numSpeakers } : {}),
    ...(detectionSources.length > 0 ? { detectionSources } : {}),
    ...(paths != null ? { paths } : {}),
  };
}

// TTS stream events are sent from native via sendEventWithName; use DeviceEventEmitter

/**
 * Create a TTS engine instance. Call destroy() on the returned engine when done to free native resources.
 *
 * @param options - TTS initialization options
 * @returns Promise resolving to a TtsEngine instance
 * @throws {Error} `TTS_INVALID_ARGUMENT` — custom model paths are incomplete or invalid.
 * @throws {Error} `TTS_INVALID_ARGUMENT` — the `lexicon` option does not fit the model type
 *   (a list for `vits`, any lexicon for `pocket` / `supertonic`, an empty list, a path with ',').
 * @throws {Error} Native init failed (`TTS initialization failed` / `TTS_INIT_FAILED`).
 * @example
 * ```typescript
 * const tts = await createTts({
 *   modelPath: { type: 'asset', path: 'models/vits-piper-en' },
 *   modelType: 'vits',
 *   modelOptions: { vits: { noiseScale: 0.667 } },
 * });
 * const sr = await tts.getSampleRate();
 * const textBuf = await createOfflineTextBufferFromText('Hello world');
 * const audioBuf = await createEmptyOfflineAudioBuffer(sr);
 * await tts.synthesize(textBuf, audioBuf);
 * await tts.destroy();
 * ```
 */
export async function createTts(
  options: TtsInitializeOptions
): Promise<TtsEngine> {
  const instanceId = `tts_${++ttsInstanceCounter}`;

  const bridgeOptions = await buildTtsInitBridgeOptions(options);

  const result = await SherpaOnnx.initializeTts(instanceId, bridgeOptions);

  if (!result.success) {
    const nativeError =
      typeof result.error === 'string' ? result.error.trim() : '';
    const detected = JSON.stringify(result.detectedModels ?? []);
    throw sdkInitError(
      'TTS_INIT_FAILED',
      nativeError.length > 0
        ? `TTS initialization failed: ${nativeError}`
        : `TTS initialization failed: ${detected}`,
      result
    );
  }

  const firstDetected = result.detectedModels?.[0];
  const effectiveModelType: TtsModelType | undefined =
    options.initMode === 'custom'
      ? options.modelType
      : options.modelType && options.modelType !== 'auto'
      ? options.modelType
      : (firstDetected?.type as TtsModelType);

  // Older native builds do not report it; plain text was never refused there.
  const acceptsText = result.acceptsText !== false;
  if (!acceptsText) {
    warnNoTextFrontendOnce(
      instanceId,
      String(firstDetected?.modelDir ?? instanceId)
    );
  }

  let destroyed = false;

  const guard = () => {
    if (destroyed) {
      throw sdkError(
        'TTS_DESTROYED',
        `TTS instance ${instanceId} has been destroyed; cannot call methods on it.`
      );
    }
  };

  const engine: TtsEngine = {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(result),
    providerAttempts: providerAttemptsOf(result),
    get acceptsText() {
      return acceptsText;
    },

    synthesize: (async (
      textIn:
        | OfflineTextBufferRef
        | OfflineTextBufferHandle
        | LiveTextBufferIdSource,
      audioOut:
        | OfflineAudioBufferRef
        | OfflineBufferHandle
        | LiveAudioBufferIdSource,
      opts?: TtsSynthesisOptions | TtsLivePipelineOptions
    ): Promise<TtsSynthesisResult | TtsPipelineHandle> => {
      guard();

      const textIsLive = isLiveTextSource(textIn);
      const audioIsLive = isLiveAudioSource(audioOut);

      if (textIsLive || audioIsLive) {
        if (!(textIsLive && audioIsLive)) {
          throw sdkError(
            'TTS_INVALID_ARGUMENT',
            'synthesize() overload mismatch. Use (OfflineText, OfflineAudio, options?) for batch or (LiveText, LiveAudio, options) for live pipeline.'
          );
        }
        return synthesizeLiveOverload(
          instanceId,
          textIn as LiveTextBufferIdSource,
          audioOut as LiveAudioBufferIdSource,
          opts as TtsLivePipelineOptions,
          effectiveModelType,
          acceptsText
        );
      }

      // Batch path
      const batchOpts = opts as TtsSynthesisOptions | undefined;
      assertNumStepsOptions(effectiveModelType, batchOpts);
      // Native order: an empty text is TTS_EMPTY_TEXT before TTS_LEXICON_MISSING.
      if (!acceptsText && !(await isOfflineTextBufferEmpty(textIn))) {
        assertAcceptsTextOrTokens(acceptsText, batchOpts);
      }
      const startedAtMs = Date.now();
      const textInId = resolvePipelineTextBufferId(
        textIn as OfflineTextBufferRef | OfflineTextBufferHandle
      );
      const audioOutId = resolvePipelineAudioBufferId(
        audioOut as OfflineAudioBufferRef | OfflineBufferHandle
      );

      const segmentation = validateSegmentationConfig({
        mode: batchOpts?.segmentation?.mode,
        policy: batchOpts?.segmentation?.policy,
        featureName: 'offline TTS',
        domain: 'text',
        supportsManual: false,
        defaultPolicy: {
          evaluator: 'text_synthetic_auto',
          sentenceBoundary: true,
          maxLengthChars: 500,
        },
        errorCode: 'SEGMENTATION_POLICY_INVALID',
      });

      if (segmentation.mode === 'off') {
        throwIfOrchestrationAborted(batchOpts?.signal);
        const emit = createTtsProgressEmitter(
          batchOpts?.onProgress,
          startedAtMs
        );
        emit({
          segmentIndex: 0,
          segmentCount: 1,
          generateFraction: 0,
        });
        await synthesizeTtsWithProgress(
          instanceId,
          textInId,
          audioOutId,
          toNativeSynthesisOptions(batchOpts) ?? undefined,
          batchOpts?.onProgress
            ? (generateFraction) => {
                emit({
                  segmentIndex: 0,
                  segmentCount: 1,
                  generateFraction,
                  elapsedMs: Date.now() - startedAtMs,
                });
              }
            : undefined,
          batchOpts?.signal
        );
        emit({
          segmentIndex: 0,
          segmentCount: 1,
          generateFraction: 1,
          elapsedMs: Date.now() - startedAtMs,
        });
        const offTimeline = batchOpts?.timeline
          ? await wholeTextTimeline(textInId, audioOutId)
          : undefined;
        return {
          status: 'complete',
          totalSegments: 1,
          completedSegments: 1,
          skippedSegments: [],
          processingTimeMs: Date.now() - startedAtMs,
          ...(offTimeline ? { timeline: offTimeline } : {}),
          linkMap: batchOpts?.linkMap,
        };
      }

      const orchestrated = await runOfflineTtsPipeline(
        textInId,
        instanceId,
        batchOpts ?? {}
      );

      let linkMap = orchestrated.linkMap ?? batchOpts?.linkMap;
      if (!linkMap?.linkMapId && orchestrated.segmentMappings.length > 0) {
        linkMap = await createSegmentLinkMap({
          textBufferId: textInId,
          audioBufferId: audioOutId,
        });
      }

      if (linkMap?.linkMapId) {
        for (const mapping of orchestrated.segmentMappings) {
          await addSegmentLink(linkMap, {
            textSegmentId: mapping.textSegmentId,
            speechSegmentId: mapping.speechSegmentId,
            linkType: 'tts_produced',
          });
        }
      }

      if (orchestrated.outputBuffer) {
        try {
          await SherpaOnnx.populateOfflineAudioBufferIfEmpty(
            audioOutId,
            orchestrated.outputBuffer.bufferId,
            undefined
          );
        } finally {
          await releasePipelineAudioBuffer(
            orchestrated.outputBuffer.bufferId
          ).catch(() => undefined);
        }
      }

      let timeline: TtsTimeline | undefined;
      if (batchOpts?.timeline) {
        const audioInfo = await getPipelineAudioBufferInfo(audioOutId);
        timeline = {
          sampleRate:
            audioInfo.kind === 'offlinePcmBuffer' ? audioInfo.sampleRate : 0,
          exact:
            !(batchOpts.overlapChars && batchOpts.overlapChars > 0) &&
            segmentation.policy?.evaluator !== 'text_punctuation_assisted',
          segments: orchestrated.timeline.map((t) => ({
            utf16Start: t.utf16Start,
            utf16End: t.utf16End,
            startSample: t.startSample,
            numSamples: t.numSamples,
            skipped: t.skipped,
          })),
        };
      }

      return {
        ...(timeline ? { timeline } : {}),
        status: orchestrated.status,
        totalSegments: orchestrated.totalSegments,
        completedSegments: orchestrated.completedSegments,
        skippedSegments: orchestrated.skippedSegments,
        ...(orchestrated.failedSegment
          ? { failedSegment: orchestrated.failedSegment }
          : {}),
        processingTimeMs: orchestrated.processingTimeMs,
        ...(linkMap ? { linkMap } : {}),
      };
    }) as TtsEngine['synthesize'],

    async updateParams(opts: TtsUpdateOptions): Promise<{
      success: boolean;
      detectedModels: DetectedModelEntry[];
    }> {
      guard();
      const updateExpanded = expandTtsUpdateOptions(opts);
      const effectiveModelTypeForUpdate =
        updateExpanded.modelType && updateExpanded.modelType !== 'auto'
          ? updateExpanded.modelType
          : effectiveModelType;
      const flatOpts = flattenTtsModelOptionsForNative(
        effectiveModelTypeForUpdate,
        updateExpanded.modelOptions
      );
      const noiseArg =
        flatOpts.noiseScale === undefined ? Number.NaN : flatOpts.noiseScale;
      const noiseWArg =
        flatOpts.noiseScaleW === undefined ? Number.NaN : flatOpts.noiseScaleW;
      const lengthArg =
        flatOpts.lengthScale === undefined ? Number.NaN : flatOpts.lengthScale;
      const raw = await SherpaOnnx.updateTtsParams(
        instanceId,
        noiseArg,
        noiseWArg,
        lengthArg
      );
      return {
        success: raw.success,
        detectedModels: (raw.detectedModels ?? []).map((m) => ({
          type: m.type,
          modelDir: m.modelDir,
        })),
      };
    },

    async getModelInfo(): Promise<TtsModelInfo> {
      guard();
      const [sampleRate, numSpeakers] = await Promise.all([
        SherpaOnnx.getTtsSampleRate(instanceId),
        SherpaOnnx.getTtsNumSpeakers(instanceId),
      ]);
      return { sampleRate, numSpeakers };
    },

    async getSampleRate(): Promise<number> {
      guard();
      return SherpaOnnx.getTtsSampleRate(instanceId);
    },

    async getNumSpeakers(): Promise<number> {
      guard();
      return SherpaOnnx.getTtsNumSpeakers(instanceId);
    },

    async destroy(): Promise<void> {
      if (destroyed) return;
      destroyed = true;
      await SherpaOnnx.destroyTts(instanceId);
    },
  };

  return engine;
}

// Export types and runtime type list
export type {
  TtsInitializeOptions,
  TtsInitializeOptionsShared,
  TtsAutoInitializeOptionsBase,
  TtsAutoInitializeOptions,
  TtsCustomInitializeOptions,
  TtsConcreteModelType,
  TtsInitializeOptionsAuto,
  TtsInitializeOptionsVits,
  TtsInitializeOptionsMatcha,
  TtsInitializeOptionsKokoro,
  TtsInitializeOptionsKitten,
  TtsInitializeOptionsPocket,
  TtsInitializeOptionsZipvoice,
  TtsInitializeOptionsSupertonic,
  TtsModelType,
  TtsModelOptions,
  TtsVitsModelOptions,
  TtsMatchaModelOptions,
  TtsKokoroModelOptions,
  TtsKittenModelOptions,
  TtsPocketModelOptions,
  TtsSupertonicModelOptions,
  TtsUpdateOptions,
  TtsUpdateOptionsEmpty,
  TtsPhonemeInput,
  TtsSynthesisOptions,
  TtsSynthesisProgress,
  TtsSynthesisResult,
  TtsTimeline,
  TtsTimelineSegment,
  TtsVoiceClone,
  TtsVoiceCloneZipvoice,
  TtsVoiceClonePocket,
  SubtitleMode,
  SubtitleGranularity,
  TtsModelInfo,
  SaveAudioTarget,
  SaveAudioTargetFile,
  SaveAudioTargetAndroidContent,
  TtsEngine,
  TtsPipelineHandle,
  TtsLivePipelineOptions,
} from './types';
export { TTS_MODEL_TYPES, isTtsModelType } from './types';
export {
  assertTtsCustomConfig,
  resolveTtsCustomConfigPaths,
  TtsErrorCode,
  type TtsCustomConfig,
  type TtsCustomConfigByModelType,
  type TtsCustomPathKey,
  type TtsKittenCustomConfig,
  type TtsKokoroCustomConfig,
  type TtsVitsCustomConfig,
} from './customConfig';
export {
  resolveLexiconPath,
  resolveTtsLanguagePolicy,
  runtimeLangDoesNotReplaceLexiconFile,
  resolveTtsLanguageMechanisms,
  supportsLexiconLanguageId,
  supportsSynthesisLang,
  synthesisLangIgnoredByUpstream,
  type TtsLanguageMechanism,
  type TtsLanguagePolicy,
} from './languagePolicy';
export {
  supportsNumSteps,
  requiresVoiceCloneForNumSteps,
  assertNumStepsOptions,
  type TtsNumStepsOptions,
} from './numStepsPolicy';
export {
  DETECTION_SOURCES,
  isDetectionSource,
  type DetectionSource,
  type DetectedModelEntry,
  type ModelDetectResultBase,
  type TtsDetectModelResult,
  type TtsLexiconLanguage,
  type AlignmentDetectModelResult,
} from '../types/modelDetect';
export {
  OrchestrationErrorCode,
  isOrchestrationCancelledError,
} from '../pipeline/cancellation';
export type { OrchestrationCancelledError } from '../pipeline/cancellation';
