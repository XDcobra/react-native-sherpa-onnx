import { TurboModuleRegistry, type TurboModule } from 'react-native';
import type { AccelerationSupport } from './provider';
import type { ExtractArchiveResult } from './extraction/types';

/**
 * TurboModule init bridge option shapes (flat ReadableMap / NSDictionary).
 * Must live in this file — React Native codegen does not resolve imported type aliases.
 * Builders: `buildSttInitBridgeOptions`, `buildStreamingSttInitBridgeOptions`, `buildTtsInitBridgeOptions`, `buildVadInitBridgeOptions`.
 */

/** `initializeStt(instanceId, options)` — offline STT. */
export type SttInitBridgeOptions = {
  initMode?: string;
  modelDir?: string;
  /** Resolved path map (encoder, tokens, …); NSDictionary / ReadableMap at native boundary. */
  modelPaths?: Object;
  quantization?: string;
  modelType?: string;
  debug?: boolean;
  hotwordsFile?: string;
  hotwordsScore?: number;
  numThreads?: number;
  provider?: string;
  ruleFsts?: string;
  ruleFars?: string;
  dither?: number;
  /** Model-specific blocks (whisper, senseVoice, …); passed through as ReadableMap. */
  modelOptions?: Object;
  modelingUnit?: string;
  bpeVocab?: string;
};

/** `initializeStreamingStt(instanceId, options)` — streaming STT (endpoint rules flattened). */
export type StreamingSttInitBridgeOptions = {
  initMode?: string;
  modelDir?: string;
  modelPaths?: Object;
  quantization?: string;
  modelType: string;
  enableEndpoint?: boolean;
  decodingMethod?: string;
  maxActivePaths?: number;
  hotwordsFile?: string;
  hotwordsScore?: number;
  modelingUnit?: string;
  bpeVocab?: string;
  numThreads?: number;
  provider?: string;
  ruleFsts?: string;
  ruleFars?: string;
  dither?: number;
  blankPenalty?: number;
  debug?: boolean;
  rule1MustContainNonSilence?: boolean;
  rule1MinTrailingSilenceMs?: number;
  rule1MinUtteranceLengthMs?: number;
  rule2MustContainNonSilence?: boolean;
  rule2MinTrailingSilenceMs?: number;
  rule2MinUtteranceLengthMs?: number;
  rule3MustContainNonSilence?: boolean;
  rule3MinTrailingSilenceMs?: number;
  rule3MinUtteranceLengthMs?: number;
};

/** `initializeTts(instanceId, options)` — offline TTS. */
export type TtsInitBridgeOptions = {
  initMode?: string;
  modelDir?: string;
  /** Resolved path map (ttsModel, tokens, …); NSDictionary / ReadableMap at native boundary. */
  modelPaths?: Object;
  quantization?: string;
  modelType: string;
  numThreads?: number;
  debug?: boolean;
  noiseScale?: number;
  noiseScaleW?: number;
  lengthScale?: number;
  ruleFsts?: string;
  ruleFars?: string;
  maxNumSentences?: number;
  silenceScale?: number;
  provider?: string;
  lexiconLanguageId?: string;
  /** Explicit lexicon file path(s), ',' joined. Replaces the lexicons found in the model directory. */
  lexicon?: string;
};

/** `initializeVad(instanceId, options)` — streaming VAD. */
export type VadInitBridgeOptions = {
  // The envelope (shared by every engine init; common/init/SoInitRequest.h).
  initMode?: string;
  modelDir?: string;
  /** Resolved path map (`model`); NSDictionary / ReadableMap at native boundary. */
  modelPaths?: Object;
  quantization?: string;
  modelType: string;
  // The option rows (public names, the keys of kVadInitRows in vad/sherpa-onnx-vad-init.h).
  numThreads?: number;
  provider?: string;
  debug?: boolean;
  sampleRate?: number;
  scoreThreshold?: number;
  minSpeechDurationMs?: number;
  minSilenceDurationMs?: number;
  maxSpeechDurationMs?: number;
  windowSize?: number;
};

/** `initializeEnhancement` / `initializeStreamingEnhancement(instanceId, options)`. */
export type EnhancementInitBridgeOptions = {
  initMode?: string;
  modelDir?: string;
  /** Resolved path map (`model`); NSDictionary / ReadableMap at native boundary. */
  modelPaths?: Object;
  quantization?: string;
  modelType: string;
  numThreads?: number;
  provider?: string;
  debug?: boolean;
};

/** `initializeSeparation(instanceId, options)`. */
export type SeparationInitBridgeOptions = {
  initMode?: string;
  modelDir?: string;
  /** Resolved path map (spleeter: vocals/accompaniment; uvr: model). */
  modelPaths?: Object;
  quantization?: string;
  modelType: string;
  numThreads?: number;
  provider?: string;
  debug?: boolean;
};

/** `initializeSpeakerEmbeddingExtractor(instanceId, options)`. */
export type SpeakerEmbeddingInitBridgeOptions = {
  initMode?: string;
  modelDir?: string;
  /** Resolved path map (`model`). */
  modelPaths?: Object;
  quantization?: string;
  modelType: string;
  numThreads?: number;
  provider?: string;
  debug?: boolean;
};

/** `initializeDiarization(instanceId, options)`. */
export type DiarizationInitBridgeOptions = {
  segmentationModel: string;
  embeddingModel: string;
  windowShiftRatio?: number;
  numClusters?: number;
  threshold?: number;
  /** Default false — upstream FastClusteringConfig.compute_confidence parity. */
  computeConfidence?: boolean;
  minDurationOnMs?: number;
  minDurationOffMs?: number;
  minActiveRatio?: number;
  numThreads?: number;
  provider?: string;
  debug?: boolean;
};

/** `initializeLanguageId(instanceId, options)`. */
export type LanguageIdInitBridgeOptions = {
  initMode?: string;
  modelDir?: string;
  /** Resolved path map (`encoder`, `decoder`); NSDictionary / ReadableMap at native boundary. */
  modelPaths?: Object;
  quantization?: string;
  modelType: string;
  tailPaddings?: number;
  numThreads?: number;
  provider?: string;
  debug?: boolean;
};

/** `initializeAudioTagging(instanceId, options)`. */
export type AudioTaggingInitBridgeOptions = {
  initMode?: string;
  modelDir?: string;
  /** Resolved path map (`model`, `labels`); NSDictionary / ReadableMap at native boundary. */
  modelPaths?: Object;
  quantization?: string;
  modelType: string;
  topK?: number;
  numThreads?: number;
  provider?: string;
  debug?: boolean;
};

/** Native result from `tagAudioOffline`. */
export type AudioTaggingProcessNativeResult = {
  events: Array<{ name: string; index: number; prob: number }>;
  audioDurationUs: number;
  elapsedMs: number;
  topK: number;
};

/** `initializeKws(instanceId, options)` — KWS engine lifecycle. */
export type KwsInitBridgeOptions = {
  encoder: string;
  decoder: string;
  joiner: string;
  tokens: string;
  keywords: string;
  keywordsScore?: number;
  keywordsThreshold?: number;
  numTrailingBlanks?: number;
  maxActivePaths?: number;
  numThreads?: number;
  provider?: string;
  debug?: boolean;
};

/** Native result from `identifyLanguageOffline`. */
export type LanguageIdProcessNativeResult = {
  lang: string;
  audioDurationUs: number;
  elapsedMs: number;
};

/** A single language switch event returned by native batch/segment processing. */
export type LanguageIdNativeSwitchEntry = {
  atUs: number;
  from: string | null;
  to: string;
  segmentIndex: number;
};

/** One detected speech segment with language information returned by native. */
export type LanguageIdNativeSegmentEntry = {
  segmentIndex: number;
  startUs: number;
  endUs: number;
  durationUs: number;
  lang: string;
};

/** Native result from `labelLanguageIdOfflineSegments`. */
export type LanguageIdLabelNativeResult = {
  labeledCount: number;
  dominantLanguage: string;
  distribution: Object;
  switches: LanguageIdNativeSwitchEntry[];
  segments: LanguageIdNativeSegmentEntry[];
};

/** Native result from `labelSpeakerIdentificationOfflineSegments`. */
export type SpeakerIdLabelNativeResult = {
  labeledCount: number;
  unknownCount: number;
};

/** Native result from `diarizeOffline` / `reclusterDiarization`. */
export type DiarizationProcessNativeResult = {
  success: boolean;
  error?: string;
  errorCode?: string;
  /**
   * Timeline in seconds. Returned by `reclusterDiarization`.
   * Product `diarizeOffline` writes `segmentsOut` natively and may omit this
   * (prefer `segmentCount`).
   */
  segments?: Array<{
    start: number;
    end: number;
    speaker: number;
    /** Present when clustering.computeConfidence was enabled. Range [-1, 1]. */
    confidence?: number;
  }>;
  /** Number of segments written to `segmentsOut` (product `diarizeOffline`). */
  segmentCount?: number;
  numSpeakers: number;
  sampleRate: number;
  speakersPerFrame?: number[];
};

/** Native result from `initializeSeparation`. */
export type SeparationInitializeNativeResult = {
  success: boolean;
  error?: string;
  /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
  executionProvider?: string;
  providerAttempts?: Array<{
    provider: string;
    outcome: string;
    reason?: string;
    message?: string;
    durationMs: number;
  }>;
  modelType?: string;
  detectedModels: Array<{ type: string; modelDir: string }>;
  sampleRate?: number;
  numStems?: number;
};

/** `initializePunctuation` / `initializeStreamingPunctuation(instanceId, options)`. */
export type PunctuationInitBridgeOptions = {
  initMode?: string;
  modelDir?: string;
  /** Resolved path map; NSDictionary / ReadableMap at native boundary. */
  modelPaths?: Object;
  quantization?: string;
  modelType: string;
  numThreads?: number;
  provider?: string;
  debug?: boolean;
};

/**
 * `initializeAlignment(instanceId, options)`. Every field is optional: an init without `modelDir`
 * and `modelPaths` is an engine without a model. The keys are the envelope of every engine init
 * plus the alignment options.
 */
export type AlignmentInitBridgeOptions = {
  /** `'auto'` (default) detects the model in `modelDir`; `'custom'` takes `modelPaths`. */
  initMode?: string;
  /** Model folder (auto). */
  modelDir?: string;
  /** Resolved absolute path map of a custom init: `model` (required), `vocab` (optional vocab.json). */
  modelPaths?: Object;
  /** `'wav2vec2'` (custom: required; auto: optional hint). */
  modelType?: string;
  /** Quantization preference of the auto detection. */
  quantization?: string;
  /** ONNX Runtime intra-op threads: unset = 0 = ONNX Runtime's own choice, otherwise a whole number >= 1. */
  numThreads?: number;
  /** Encoded provider request (`encodeProviderRequest`). */
  provider?: string;
};

/** `initializeOcr(instanceId, options)`. */
export type OcrInitBridgeOptions = {
  initMode?: string;
  /** Folder layout (auto). Optional for custom when `modelPaths` is set. */
  modelDir?: string;
  /** Resolved absolute path map for custom init. */
  modelPaths?: Object;
  modelType: string;
  numThreads?: number;
  provider?: string;
  // ppocr
  maxSideLen?: number;
  enableOrientationClassifier?: boolean;
  // doctr
  detBoxThresh?: number;
  detBoxScoreThresh?: number;
  detUnclipRatio?: number;
  /** VLM generation cap (`doc_vlm` / `nemotron_parse` / `paddleocr_vl`). Omit → native 0 → 8192. */
  maxNewTokens?: number;
  /** paddleocr_vl smart_resize cap. Omit → native 0 → 1003520. */
  maxPixels?: number;
  quantization?: string;
};

export type OcrRecognizeNativeResult = {
  family: string;
  spanCount: number;
  raw?: string;
  stopReason?: string;
  complete?: boolean;
  instructionSpec?: string;
  content?: {
    format: string;
    value: string;
    language?: string;
  };
  elements?: Array<{
    kind: string;
    frameIndex: number;
    quad?: number[];
    utf16Start?: number;
    utf16End?: number;
    headingLevel?: number;
    checked?: boolean;
  }>;
};

/** `ocrRecognize(..., options)`. */
export type OcrRecognizeBridgeOptions = {
  frames?: number[];
  granularity?: string;
  operationId?: string;
  /** Native coalesce interval. Default 200. `0` = unthrottled. */
  progressMinIntervalMs?: number;
  /** Wire spec from `encodeOcrRecognizeSpec`. Kotlin/ObjC forward unchanged. */
  recognizeSpec?: string;
  /** `'ltr'` (default) | `'rtl'`: reading order of line-level families. */
  readingDirection?: string;
};

/** Native result from `detectOcrModel`. */
export type OcrDetectNativeResult = {
  success: boolean;
  error?: string;
  errorMessage?: string;
  errorCode?: string;
  modelType?: string;
  family?: string;
  detectedModels?: Array<{ type: string; modelDir: string }>;
  paths?: {
    det?: string;
    rec?: string;
    cls?: string;
    rec_dict?: string;
    /** `ocr_manifest.json` — doctr and doc_vlm. */
    manifest?: string;
    vision_encoder?: string;
    vision_encoder_data?: string;
    embed_tokens?: string;
    embed_tokens_data?: string;
    embedding?: string;
    embedding_data?: string;
    decoder?: string;
    decoder_data?: string;
    tokenizer?: string;
    patch_embed?: string;
    patch_embed_data?: string;
    pos_embed?: string;
  };
  detectionSources?: string[];
  /** Curated / heuristic language rows from native detect. */
  languages?: NativePublicLanguageRow[];
  quantization?: string;
  sizeTier?: string;
  hasDet?: boolean;
  hasRec?: boolean;
  hasCls?: boolean;
  hasRecYml?: boolean;
};

/** Structured language row from native detect bridge. */
export type NativePublicLanguageRow = {
  iso6391Hint: string;
  id: string;
};

/** Native unified detect bridge result (see `detectModel` in detectModel.ts). */
export type UnifiedDetectNativeResult = {
  matched: boolean;
  success: boolean;
  category?: string;
  modelType?: string;
  languages?: NativePublicLanguageRow[];
  quantization?: string;
  sizeTier?: string;
  isStreaming?: boolean;
  isHardwareSpecificUnsupported?: boolean;
  detectedModels: Array<{ type: string; modelDir: string }>;
  detectionSources?: string[];
  paths?: Object;
  /** QNN pack facts read from the files (strings; STT context-binary packs only). */
  qnn?: { [key: string]: string };
  error?: string;
};

export interface Spec extends TurboModule {
  /**
   * Test method to verify sherpa-onnx native library is loaded.
   */
  testSherpaInit(): Promise<string>;

  /**
   * Last native activity ring buffer as JSON (see `parseNativeDiagnosticSnapshot`).
   */
  getNativeDiagnosticSnapshot(): Promise<string>;

  /**
   * Opt-out for native diagnostics. Omit call to keep defaults (enabled + signal handler).
   */
  configureNativeDiagnostics(config: {
    enabled?: boolean;
    installSignalHandler?: boolean;
  }): Promise<void>;

  /**
   * Debug-only OOM fault injection override (`null` clears it). Resolves whether
   * injection is compiled into this build; false (and a no-op) in release builds.
   */
  setDebugOomInjection(spec: string | null): Promise<boolean>;

  /**
   * The OOM injection spec in effect (override, else system property / environment
   * variable); empty when off or in release builds.
   */
  getDebugOomInjection(): Promise<string>;

  /**
   * Install JSI bindings for high-performance sample transport.
   * Normally auto-installed during module init. Exposed as fallback.
   */
  installJsi(): boolean;

  // ==================== STT Methods ====================

  /**
   * Initialize Speech-to-Text (STT) with model directory.
   * @param instanceId - Unique ID for this engine instance (from createStt)
   * @param options - Flat init options (see `buildSttInitBridgeOptions` in sttNativeBridge.ts)
   */
  initializeStt(
    instanceId: string,
    options: SttInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    /** Present when success is false (native structured failure). */
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    decodingMethod?: string;
  }>;

  /**
   * Detect STT model type and structure without initializing the recognizer.
   * Uses the same native detection logic as initializeStt.
   * @param modelDir - Absolute path to extracted model directory, or empty string for asset-name-only detection.
   * @param assetName - Release asset stem / folder basename (e.g. sherpa-onnx-whisper-tiny); null/empty when scanning modelDir only.
   * @param modelType - Optional: explicit type or 'auto' (default)
   * @param quantization - Optional: string quantization preference (e.g. 'int8', 'fp16', 'int4', 'fp32', 'auto')
   * @param debug - Optional: enable verbose native logging
   * @returns Object with unified detect fields plus STT-specific `isHardwareSpecificUnsupported`.
   */
  detectSttModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null,
    debug?: boolean
  ): Promise<{
    success: boolean;
    /** Present when success is false (or native included a message). */
    error?: string;
    /** True when the model's online-streaming compatibility has been confirmed by the native guard (or heuristically inferred in name-only mode). */
    isStreaming?: boolean;
    /** True when detection failed because the model targets unsupported hardware (RK35xx, Ascend, CANN). Use to show a specific message or block init. */
    isHardwareSpecificUnsupported?: boolean;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    /** Structured language rows from native detect (catalog SSOT). */
    languages?: NativePublicLanguageRow[];
    /** fp16, int8, int8-quantized, unknown — from name heuristics. */
    quantization?: string;
    /** Optional trace strings from native (see DetectionSource in src/types/modelDetect.ts). */
    detectionSources?: string[];
    /** Resolved non-empty path keys from native file-based detection. */
    paths?: Object;
  }>;

  // ==================== Offline STT (by-reference) ====================

  /**
   * Transcribe from a pipeline offline audio buffer into an offline text buffer.
   * The text buffer is populated with the recognition result.
   * @param instanceId - STT engine instance ID
   * @param bufferId - Offline audio buffer handle (off_…)
   * @param textOutBufferId - Offline text buffer handle (txt_off_…) to write result into
   */
  transcribe(
    instanceId: string,
    bufferId: string,
    textOutBufferId: string
  ): Promise<void>;

  /**
   * Update recognizer config at runtime.
   */
  setSttConfig(instanceId: string, options: Object): Promise<void>;

  /**
   * Release STT resources.
   */
  destroyStt(instanceId: string): Promise<void>;

  // ==================== Online (streaming) STT Methods ====================

  /**
   * Initialize OnlineRecognizer for streaming STT (single options object to avoid iOS TurboModule marshalling crash with many args).
   * @param instanceId - Unique ID for this engine instance (from createStreamingStt)
   * @param options - All init options (modelDir, modelType, enableEndpoint, decodingMethod, maxActivePaths, and optional endpoint/rule params).
   *   `options.dither`: accepted; currently has no effect on either platform (native `FeatureConfig` has no dither field).
   * @returns `{ success: true }` on success, or `{ success: false, error?: string }` on structured native failure.
   */
  initializeStreamingStt(
    instanceId: string,
    options: StreamingSttInitBridgeOptions
  ): Promise<{
    success: boolean;
    error?: string;
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
  }>;

  /** Start native streaming STT pipeline: live audio buffer -> live text buffer. */
  startSttPipeline(
    instanceId: string,
    audioInLiveBufferId: string,
    textOutLiveBufferId: string,
    chunkSize?: number
  ): Promise<{ pipelineId: string }>;

  /** Release OnlineRecognizer and stop any active STT pipeline for this instance. */
  destroyStreamingStt(instanceId: string): Promise<void>;

  /**
   * Start a live-offline STT pipeline: a segmentation engine drives the live audio buffer,
   * and the offline recognizer processes each committed speech segment.
   * Returns a pipelineId compatible with stopStreamingPipeline / flushStreamingPipeline / etc.
   */
  startSttOfflineLivePipeline(
    instanceId: string,
    audioInLiveBufferId: string,
    textOutLiveBufferId: string,
    options: {
      attachedSegmentationEngineId: string;
      segmentLiveBufferId: string;
    }
  ): Promise<{ pipelineId: string }>;

  /**
   * Start a live-offline Enhancement pipeline.
   * Restricts evaluator to `continuous_frames`.
   */
  startEnhancementOfflineLivePipeline(
    instanceId: string,
    audioInLiveBufferId: string,
    audioOutLiveBufferId: string,
    options: {
      attachedSegmentationEngineId: string;
      segmentLiveBufferId: string;
    }
  ): Promise<{ pipelineId: string }>;

  // ==================== Pipeline Audio Buffers ====================

  /**
   * Decode an audio file into an offline audio buffer.
   * Uses AudioDecodeSession (FFmpeg + WAV fast path).
   * @param source - Serialized FileSource (ReadableMap with `kind` discriminator)
   * @param targetSampleRateHz - 0 = keep source rate, >0 = force that rate.
   *                             Public API passes 16000 when omitted.
   * @param forceMono - true = downmix to mono; false = keep the source channels
   *                    (interleaved; the result's `channelCount` is the source count)
   * @param operationId - For progress events + cancellation
   */
  decodeFileToOfflineBuffer(
    source: Object,
    targetSampleRateHz: number,
    forceMono: boolean,
    allowDemuxerAutoProbe: boolean,
    operationId: string
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    sampleRate: number;
    channelCount: number;
    numSamples: number;
    durationUs: number;
  }>;

  /**
   * Probe audio file duration from container metadata (no decode).
   * JS wrapper: `probeAudioFileDuration` from `react-native-sherpa-onnx/audio`.
   * @param source - Serialized FileSource (same format as decodeFileToOfflineBuffer)
   */
  probeAudioFileDuration(source: Object): Promise<{
    durationUs: number;
    isExact: boolean;
  }>;

  /**
   * Probe container format and primary audio codec (no PCM decode).
   * JS wrapper: `probeAudioFileContainer` from `react-native-sherpa-onnx/audio`.
   */
  probeAudioFileContainer(source: Object): Promise<{
    inputFormatName: string;
    codecName: string;
  }>;

  /**
   * Compute a static frequency-spectrum visualization profile.
   *
   * Input payload is a discriminated object:
   * - `{ kind: 'file', source: FileSource }`
   * - `{ kind: 'offline', bufferId: 'off_...' }`
   * - `{ kind: 'live', handle: 'live_...' }` (must be finalized)
   *
   * Options are flattened for TurboModule codegen.
   */
  computeAudioVisualizationProfile(
    input: Object,
    options: Object
  ): Promise<{
    kind: string;
    sampleRate: number;
    durationUs: number;
    barCount: number;
    levels: number[];
    frameCount: number;
    frameDurationUs: number;
    framesTransferId?: string;
  }>;

  /**
   * Persist a visualization profile as a `sherpa_viz_v1` sidecar.
   * `persist.destination` is required (FileDestination).
   */
  saveAudioVisualizationProfile(
    profile: Object,
    persist: Object
  ): Promise<{
    format: string;
    kind: string;
    barCount: number;
    durationUs: number;
    sampleRate: number;
    hasFrames: boolean;
    output: { outputKind: string; outputPath: string };
  }>;

  /**
   * Load a visualization profile sidecar (no PCM decode).
   * `source` is a FileSource or `{ kind: 'file', source: FileSource }`.
   */
  loadAudioVisualizationProfile(
    source: Object,
    options?: Object
  ): Promise<{
    kind: string;
    sampleRate: number;
    durationUs: number;
    barCount: number;
    levels: number[];
    frameCount: number;
    frameDurationUs: number;
    framesTransferId?: string;
  }>;

  /**
   * Create an offline audio buffer from a live buffer.
   * @param liveBufferId - The live buffer to snapshot/convert.
   * @param options.mode - "fullIfSpooled" (default) or "windowSnapshot".
   * @param options.targetSampleRateHz - omit/0 keep live rate; >0 force (native resample).
   */
  createOfflineAudioBufferFromLive(
    liveBufferId: string,
    options?: Object
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    sampleRate: number;
    channelCount: number;
    numSamples: number;
    durationUs: number;
  }>;

  /**
   * Create a new offline audio buffer from an existing offline buffer.
   * @param offlineBufferId - Source offline buffer (remains valid).
   * @param options.targetSampleRateHz - omit/0 keep source rate; >0 force (native resample).
   */
  createOfflineAudioBufferFromOffline(
    offlineBufferId: string,
    options?: Object
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    sampleRate: number;
    channelCount: number;
    numSamples: number;
    durationUs: number;
  }>;

  /**
   * Create a new offline audio buffer holding `mix - gain * part`, sample by sample.
   * Both sources stay valid. Same sample rate and channel count required; the shorter
   * source counts as silence past its end.
   * @param options.gain - factor applied to `part` before subtracting (default 1).
   */
  createOfflineAudioBufferFromDifference(
    mixBufferId: string,
    partBufferId: string,
    options?: Object
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    sampleRate: number;
    channelCount: number;
    numSamples: number;
    durationUs: number;
  }>;

  /**
   * Transfer a finalized live audio buffer spool into an offline buffer without copying.
   * The source live buffer becomes invalidated after successful transfer.
   */
  transferOfflineAudioBufferFromLive(
    liveBufferId: string,
    mode?: string
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    sampleRate: number;
    channelCount: number;
    numSamples: number;
    durationUs: number;
  }>;

  /**
   * Create an empty offline audio buffer as output target (e.g. for TTS synthesis).
   * The buffer starts unpopulated; native synthesis fills it exactly once.
   * @param sampleRate - Expected sample rate (must match model output rate for TTS).
   * @param channelCount - Channel count (only 1/mono supported).
   */
  createEmptyOfflineAudioBuffer(
    sampleRate: number,
    channelCount?: number
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    sampleRate: number;
    channelCount: number;
    numSamples: number;
    durationUs: number;
  }>;

  /**
   * Populate an existing empty offline audio buffer exactly once by adopting
   * storage from another offline audio buffer.
   *
   * The source buffer is invalidated/consumed after successful adoption.
   */
  populateOfflineAudioBufferIfEmpty(
    targetBufferId: string,
    sourceBufferId: string,
    options?: Object
  ): Promise<void>;

  /**
   * Create an empty live audio buffer with a rolling-window ring buffer.
   * @param options.sampleRate - Sample rate in Hz. Public API defaults to 16000 when omitted.
   * @param options.ringMs - Ring buffer window size in ms (default: 60000).
   * @param options.retentionMode - Retention mode: 'auto' | 'session' | 'maxDuration' | 'path' | 'none'.
   *                                  ('auto' keeps the session; 'maxDuration' keeps the newest retentionMs.)
   * @param options.retentionMs - Retention length in ms for 'maxDuration' mode (a finite number > 0).
   * @param options.retentionPath - Explicit path for spool file.
   * @param options.retentionTemporary - With mode 'path': the SDK owns the file and deletes it on release
   *                                     (an SDK-internal accumulator); otherwise the caller's path is kept.
   * @param options.emitAppendedEvents - If true, emit pipelineLiveAudioChunk when new frames are appended (all producers).
   * @param options.appendEventMinIntervalMs - Optional append-event throttle/coalesce interval in ms (default: 0).
   */
  createEmptyLiveAudioBuffer(options: {
    sampleRate: number;
    channelCount?: number;
    ringMs?: number;
    retentionMode?: string;
    retentionMs?: number;
    retentionPath?: string;
    retentionTrim?: string;
    retentionTrimMaxMs?: number;
    retentionTemporary?: boolean;
    emitAppendedEvents?: boolean;
    appendEventMinIntervalMs?: number;
  }): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    sampleRate: number;
    channelCount: number;
    numSamples: number;
    durationUs: number;
    totalSamplesWritten: number;
    ringEvictedSamples: number;
    hasActiveSpool: boolean;
    spoolFailed?: boolean;
  }>;

  /**
   * Append all samples from an offline buffer to a live buffer.
   */
  appendOfflineToLiveAudioBuffer(
    liveBufferId: string,
    offlineBufferId: string
  ): Promise<void>;

  /**
   * Finalize a live audio buffer (recording → finished).
   * No more appends allowed after this. Patches spool WAV header if persistence is active.
   */
  finalizeLiveAudioBuffer(liveBufferId: string): Promise<void>;

  /**
   * Get info for any pipeline audio buffer (offline or live).
   */
  getPipelineAudioBufferInfo(bufferId: string): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    sampleRate: number;
    channelCount: number;
    numSamples: number;
    durationUs: number;
    totalSamplesWritten?: number;
    ringEvictedSamples?: number;
    hasActiveSpool?: boolean;
    spoolFailed?: boolean;
  }>;

  /**
   * Release any pipeline audio buffer (offline or live).
   */
  releasePipelineAudioBuffer(bufferId: string): Promise<void>;

  /**
   * Start microphone capture directly into a live audio buffer (no JS roundtrip).
   * The mic writes resampled Float32 samples directly into the live buffer's ring.
   * Append events follow the live buffer's create-time settings.
   */
  startMicToLiveAudioBuffer(liveBufferId: string): Promise<void>;

  /**
   * Pause the running mic capture: nothing is appended until resume, the buffer, spool and
   * live session stay the same. Rejects with `AUDIO_INVALID_STATE` when no capture runs.
   */
  pauseMicToLiveAudioBuffer(): Promise<void>;

  /**
   * Resume a paused mic capture (any pause reason) in the same buffer. Rejects with
   * `AUDIO_INVALID_STATE` when no capture exists, with `AUDIO_BUFFER_NOT_RECORDING` when the live
   * buffer was finalized meanwhile and with `AUDIO_CAPTURE_FAILED` when the microphone cannot be
   * taken back yet; the capture then stays paused.
   */
  resumeMicToLiveAudioBuffer(): Promise<void>;

  /** `{ state: 'idle' | 'recording' | 'paused', pauseReason, liveBufferId }` of the mic capture. */
  getMicCaptureState(): Promise<Object>;

  /** List available input devices for microphone capture routing. */
  listAvailableInputDevices(): Promise<
    Array<{
      id: string;
      name: string;
      kind: string;
      selected: boolean;
      default: boolean;
      canSelect: boolean;
    }>
  >;

  /**
   * Stop microphone capture to a live audio buffer.
   */
  stopMicToLiveAudioBuffer(): Promise<void>;

  // ==================== File Ingest to Live Buffer ====================

  /** Start streaming file decode into an existing live buffer.
   *  The file is decoded to the live buffer's rate: targetSampleRateHz 0 = that rate,
   *  any other value than the buffer's rate rejects with AUDIO_INVALID_ARGUMENT.
   */
  startFileIngestToLiveBuffer(
    liveBufferId: string,
    source: Object,
    targetSampleRateHz: number,
    forceMono: boolean,
    autoFinalize: boolean,
    backpressure: string,
    allowDemuxerAutoProbe: boolean,
    operationId: string
  ): Promise<{ ingestId: string }>;

  /** Query file ingest status. */
  getFileIngestStatus(ingestId: string): Promise<{
    isRunning: boolean;
    framesIngested: number;
    totalFramesEstimate: number;
    percent: number;
    error?: string;
  }>;

  /** Cancel a running decode operation (offline or ingest). */
  cancelDecode(operationId: string): Promise<void>;

  // ==================== Pipeline Text Buffers ====================

  /**
   * Create an empty offline text buffer as output target for offline STT.
   */
  createEmptyOfflineTextBuffer(): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    utf16Length: number;
    tokenCount: number;
    timestampCount: number;
    durationCount: number;
    spatialSpanCount: number;
    hasLang: boolean;
    hasEmotion: boolean;
    hasEvent: boolean;
    hasSpatialSpans: boolean;
  }>;

  /**
   * Create an offline text buffer from a live text buffer (snapshot or finalized).
   * @param liveBufferId - Live text buffer handle
   * @param mode - "fullIfSpooled" or "windowSnapshot"
   */
  createOfflineTextBufferFromLive(
    liveBufferId: string,
    mode?: string
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    utf16Length: number;
    tokenCount: number;
    timestampCount: number;
    durationCount: number;
    spatialSpanCount: number;
    hasLang: boolean;
    hasEmotion: boolean;
    hasEvent: boolean;
    hasSpatialSpans: boolean;
  }>;

  /**
   * Create an offline text buffer pre-populated with the given text.
   * Used as TTS input source for direct text-to-speech synthesis.
   * @param text - The text content to populate the buffer with.
   * @param options - Optional metadata (lang, emotion, event).
   */
  createOfflineTextBufferFromText(
    text: string,
    options?: Object
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    utf16Length: number;
    tokenCount: number;
    timestampCount: number;
    durationCount: number;
    spatialSpanCount: number;
    hasLang: boolean;
    hasEmotion: boolean;
    hasEvent: boolean;
    hasSpatialSpans: boolean;
  }>;

  /**
   * Populate an existing empty offline text buffer exactly once.
   * Rejects when the buffer does not exist or was already populated.
   * @param options - Optional metadata: `lang`, `emotion`, `event` (strings) and
   *   `tokens` (string[]), `timestamps` / `durations` (number[], seconds).
   */
  populateOfflineTextBufferIfEmpty(
    bufferId: string,
    text: string,
    options?: Object
  ): Promise<void>;

  /**
   * Create a live text buffer for streaming/incremental text.
   */
  createLiveTextBuffer(options: {
    windowMaxChars?: number;
    maxSegments?: number;
    spoolingMode?: string;
    spoolingPath?: string;
    spoolingTemporary?: boolean;
    spoolingThresholdBytes?: number;
    emitPartialEvents?: boolean;
    partialEventMinIntervalMs?: number;
  }): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    totalCharsWritten: number;
    revision: number;
    segmentCount: number;
    spoolMode?: string;
    spoolEnabled?: boolean;
    spoolReady?: boolean;
    spoolBytes?: number;
    spoolPath?: string;
  }>;

  /**
   * Create a live text buffer seeded from an offline text buffer.
   */
  createLiveTextBufferFromOffline(offlineBufferId: string): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    totalCharsWritten: number;
    revision: number;
    segmentCount: number;
    spoolMode?: string;
    spoolEnabled?: boolean;
    spoolReady?: boolean;
    spoolBytes?: number;
    spoolPath?: string;
  }>;

  /**
   * Finalize a live text buffer (recording → finished).
   */
  finalizeLiveTextBuffer(liveBufferId: string): Promise<void>;

  /**
   * Get info for any pipeline text buffer (offline or live).
   */
  getPipelineTextBufferInfo(bufferId: string): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    utf16Length?: number;
    tokenCount?: number;
    timestampCount?: number;
    durationCount?: number;
    spatialSpanCount?: number;
    hasLang?: boolean;
    hasEmotion?: boolean;
    hasEvent?: boolean;
    hasSpatialSpans?: boolean;
    totalCharsWritten?: number;
    revision?: number;
    segmentCount?: number;
    spoolMode?: string;
    spoolEnabled?: boolean;
    spoolReady?: boolean;
    spoolBytes?: number;
    spoolPath?: string;
  }>;

  /**
   * Release any pipeline text buffer (offline or live).
   */
  releasePipelineTextBuffer(bufferId: string): Promise<void>;

  // ==================== Offline ImageBuffer ====================

  /** Create an empty offline image buffer (`img_off_*`). */
  createEmptyOfflineImageBuffer(): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    totalBytes: number;
    storageKind: string;
  }>;

  /**
   * Probe image format and coded size from magic bytes + headers (no RGB, no ImageBuffer).
   * JS wrapper: `probeImageFileContainer` from `react-native-sherpa-onnx/imagebuffer`.
   */
  probeImageFileContainer(source: Object): Promise<{
    inputFormatName: string;
    codecName: string;
    codedWidth: number;
    codedHeight: number;
  }>;

  /**
   * Decode one or more images from serialized {@link FileSource} maps into an offline ImageBuffer.
   * Native options: `{ maxSide?: number, hotFrames?: number, operationId?: string }`.
   * Progress events: `SherpaOnnxImageProgress` with `{ operationId, done, total, phase }`.
   * Public JS API wraps this with `onProgress` / `AbortSignal`.
   */
  createOfflineImageBufferFromFiles(
    sources: Object[],
    options?: Object
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    totalBytes: number;
    storageKind: string;
  }>;

  /**
   * Decode image blobs (base64 strings) into an offline ImageBuffer.
   * Native options: `{ maxSide?: number, hotFrames?: number, operationId?: string }`.
   */
  createOfflineImageBufferFromBase64(
    base64List: string[],
    options?: Object
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    totalBytes: number;
    storageKind: string;
  }>;

  getOfflineImageBufferInfo(bufferId: string): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    totalBytes: number;
    storageKind: string;
    totalFramesWritten?: number;
    ringEvictedFrames?: number;
    hasActiveSpool?: boolean | string;
  }>;

  getOfflineImageBufferFrameInfo(
    bufferId: string,
    frameIndex: number
  ): Promise<{
    index: number;
    width: number;
    height: number;
    expectedWidth?: number;
    expectedHeight?: number;
    byteSize: number;
    storageKind: string;
    pageNumber?: number;
    dpi?: number;
    sectionIndex?: number;
    href?: string;
    sourceVideoBufferId?: string;
    sourcePtsUs?: number;
    sourceFrameIndex?: number;
  }>;

  /**
   * Ensure a frame's RGB is resident (no-op info for non-lazy buffers).
   * For lazy file/PDF buffers: decode/rasterize cold slot, update LRU, may prefetch ±1.
   * Finished live (`img_live_*`) decodes from the compressed ring/spool.
   */
  ensureOfflineImageBufferFrame(
    bufferId: string,
    frameIndex: number
  ): Promise<{
    index: number;
    width: number;
    height: number;
    byteSize: number;
    storageKind: string;
    pageNumber?: number;
    dpi?: number;
    sectionIndex?: number;
    href?: string;
    sourceVideoBufferId?: string;
    sourcePtsUs?: number;
    sourceFrameIndex?: number;
  }>;

  releasePipelineImageBuffer(bufferId: string): Promise<void>;

  /** Cancel an in-flight create by native operationId (used internally via AbortSignal). */
  cancelOfflineImageBufferCreate(operationId: string): Promise<void>;

  /**
   * Encode one OfflineImageBuffer frame to a FileDestination.
   * `destination` is a serialized FileDestination map (same as saveAudioBufferToFile).
   * `options`: `{ format?: string, quality?: number, maxSide?: number, encodePolicy?: string }`.
   * Returns `{ outputKind, outputPath }` for ResolvedFileRef parsing.
   */
  exportOfflineImageBufferFrame(
    bufferId: string,
    frameIndex: number,
    destination: Object,
    options?: Object
  ): Promise<{ outputKind: string; outputPath: string }>;

  // ==================== Live ImageBuffer ====================

  createEmptyLiveImageBuffer(options?: Object): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    totalBytes?: number;
    storageKind?: string;
    totalFramesWritten?: number;
    ringEvictedFrames?: number;
    hasActiveSpool?: boolean | string;
  }>;

  appendLiveImageFrame(
    bufferId: string,
    base64Bytes: string
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    totalBytes?: number;
    storageKind?: string;
    totalFramesWritten?: number;
    ringEvictedFrames?: number;
    hasActiveSpool?: boolean | string;
  }>;

  ingestFileToLiveImageBuffer(
    source: Object,
    bufferId: string
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    totalBytes?: number;
    storageKind?: string;
    totalFramesWritten?: number;
    ringEvictedFrames?: number;
    hasActiveSpool?: boolean | string;
  }>;

  finalizeLiveImageBuffer(bufferId: string): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    totalBytes?: number;
    storageKind?: string;
    totalFramesWritten?: number;
    ringEvictedFrames?: number;
    hasActiveSpool?: boolean | string;
  }>;

  // ==================== Offline OCR ====================

  /** Family-aware OCR pack detect (ppocr Det+Rec+dict). */
  detectOcrModel(
    modelDir: string,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<OcrDetectNativeResult>;

  /** Load an OCR engine instance (Cpp OcrEngine + backend). */
  initializeOcr(
    instanceId: string,
    /**
     * {@link OcrInitBridgeOptions}. Declared `Object` so the iOS bridge gets
     * an `NSDictionary` (it reads nested `modelPaths` and family keys).
     */
    options: Object
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    instanceId: string;
    modelType: string;
    tasks?: string[];
    granularities?: string[];
    supportsCrop?: boolean;
    producesElements?: boolean;
  }>;

  /**
   * Recognize frames from an offline ImageBuffer into an empty OfflineTextBuffer.
   * Progress events: `SherpaOnnxOcrProgress` with
   * `{ operationId, done, total, phase, frameIndex, frameCount }`.
   * `total === 0` means the phase has no determinate bar.
   * Native coalesces ticks at `progressMinIntervalMs` (default 200).
   */
  ocrRecognize(
    instanceId: string,
    imageBufferId: string,
    textOutBufferId: string,
    /** {@link OcrRecognizeBridgeOptions}, as an `NSDictionary` on iOS. */
    options?: Object
  ): Promise<OcrRecognizeNativeResult>;

  /** Cancel an in-flight OCR recognize by native operationId. */
  cancelOcrRecognize(operationId: string): Promise<void>;

  destroyOcr(instanceId: string): Promise<void>;

  // ==================== Offline PDF (text layer; opt-in PDFium) ====================

  /** True when this native binary was built with PDFium linked. */
  isPdfiumEnabled(): Promise<boolean>;

  /**
   * Extract digital PDF text layer into an empty OfflineTextBuffer.
   * Rejects with PDF_PDFIUM_DISABLED when PDFium was not enabled at build time.
   * `options.password` is the user/owner password for standard PDF encryption.
   * `options.layout`: `'lines'` (default) or `'paragraphs'` (reading structure).
   */
  extractPdfTextLayer(
    source: Object,
    textOutBufferId: string,
    options?: Object | null
  ): Promise<{
    pageCount: number;
    pagesWithText: number;
    utf16Length: number;
    spatialSpanCount: number;
    /** Layout "paragraphs": reading structure summary (format "pdf"). */
    structure?: {
      format: string;
      version: number;
      blockCount: number;
      sections: Array<{
        sectionIndex: number;
        href: string;
        kind: string;
        title?: string;
        titleSource: string;
        label?: string;
        utf16Start: number;
        utf16End: number;
        firstBlock: number;
        blockCount: number;
      }>;
      metadata: { title?: string; creator?: string; language?: string };
    };
  }>;

  /**
   * Rasterize PDF pages into a new OfflineImageBuffer (RGB8 frames with pageNumber).
   * Rejects with PDF_PDFIUM_DISABLED when PDFium was not enabled at build time.
   * `options.password` is the user/owner password for standard PDF encryption.
   */
  rasterizePdfPages(
    source: Object,
    options?: Object | null
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    totalBytes: number;
    storageKind: string;
    pageCount: number;
  }>;

  // ==================== Offline e-documents (EPUB/FB2/CBZ/CBR; libarchive) ====================

  /**
   * Extract markup into an empty OfflineTextBuffer (`origin: 'markup'`).
   * Progress events: `SherpaOnnxDocProgress` `{ done, total, phase }`.
   */
  extractDocumentText(
    source: Object,
    textOutBufferId: string,
    options?: Object | null
  ): Promise<{
    format: string;
    sectionCount: number;
    sections: Array<{ sectionIndex: number; href?: string; kind: string }>;
    imageOnlySections: Array<{
      sectionIndex: number;
      href?: string;
      kind: string;
    }>;
    spatialSpanCount: number;
    /** Reading structure summary (blocks stay native on the text buffer). */
    structure?: {
      format: string;
      version: number;
      blockCount: number;
      sections: Array<{
        sectionIndex: number;
        href: string;
        kind: string;
        title?: string;
        titleSource: string;
        utf16Start: number;
        utf16End: number;
        firstBlock: number;
        blockCount: number;
      }>;
      metadata: { title?: string; creator?: string; language?: string };
    };
  }>;

  // ========== Reader (react-native-sherpa-onnx/reader) ==========

  /** Lowercase hex SHA-256 of a FileSource (reader `documentKey`). */
  computeFileSourceSha256(source: Object): Promise<string>;

  /**
   * Native reader document from a text buffer with a reading structure (+
   * optional image buffer from `extractDocumentImages({ scope: 'all' })`).
   * Resolves the document summary as JSON.
   */
  createReaderDocument(
    textBufferId: string,
    imageBufferId: string,
    documentKey: string
  ): Promise<string>;

  /** Page document over an image buffer (one page per frame). Resolves the summary JSON. */
  createReaderPagesDocument(
    imageBufferId: string,
    documentKey: string
  ): Promise<string>;

  /** Attaches an OCR text buffer to the pages it was recognized from. Resolves the new summary JSON. */
  attachReaderPageText(
    documentId: string,
    textBufferId: string
  ): Promise<string>;

  /** Pages that can get OCR text: `{ imageBufferId, pages: [{ sectionId, blockId, frame, hasText }] }` JSON. */
  getReaderPages(documentId: string): Promise<string>;

  /** Inserts an app section; block arrays are parallel. Resolves the new summary JSON. */
  insertReaderSection(
    documentId: string,
    after: string,
    sectionId: string,
    title: string,
    keys: Array<string>,
    types: Array<string>,
    texts: Array<string>,
    levels: Array<number>
  ): Promise<string>;

  /** Removes an app section. Resolves the new summary JSON. */
  removeReaderSection(documentId: string, sectionId: string): Promise<string>;

  /** Blocks [start, start + maxCount) as JSON (max 4096 per call). */
  getReaderBlocks(
    documentId: string,
    start: number,
    maxCount: number,
    includeText: boolean
  ): Promise<string>;

  /** Nearest block with `textHash` (JSON `{blockId, sectionId}` or `null`). */
  findReaderBlockByHash(
    documentId: string,
    textHash: string,
    hintBlockId: string
  ): Promise<string>;

  /**
   * Maps text-buffer UTF-16 ranges onto reader locators. Resolves a JSON array
   * with `{from, to}` locators or `null` per range.
   */
  mapReaderTextRanges(
    documentId: string,
    utf16Starts: number[],
    utf16Ends: number[],
    /** "" = the document's text buffer; else a slice from createReaderTextSlice. */
    sliceBufferId: string
  ): Promise<string>;

  /** Text slice for reading aloud: `{ bufferId, length, from, to }` JSON. `toBlockId` "" = no end; `maxLength` <= 0 = no limit. */
  createReaderTextSlice(
    documentId: string,
    fromBlockId: string,
    fromOffset: number,
    toBlockId: string,
    maxLength: number
  ): Promise<string>;
  /** JSON array of `{ title, level, sectionId, blockId }` (reader contents). */
  getReaderToc(documentId: string): Promise<string>;
  /** JSON array of `{ blockId, index, start, end }`: the sentences of the given blocks. */
  getReaderSentences(
    documentId: string,
    blockIds: Array<string>
  ): Promise<string>;

  releaseReaderDocument(documentId: string): Promise<boolean>;

  /** Writes the recognized pages to a sidecar file (encoded natively). */
  saveReaderRecognition(
    documentId: string,
    destination: Object,
    modelId: string,
    overwrite: boolean,
    createParentDirectories: boolean
  ): Promise<{ pages: number; outputKind: string; outputPath: string }>;

  /** Reads a sidecar file and attaches its pages natively. Resolves the new summary JSON. */
  loadReaderRecognition(
    documentId: string,
    source: Object,
    modelId: string
  ): Promise<string>;

  /** Container format by content ("epub", "fb2", "mobi", "cbz", "cbr", "pdf"; "" = unknown). */
  detectDocumentFormat(source: Object): Promise<string>;

  /**
   * Extract image-only sections / CBZ / CBR into a new OfflineImageBuffer.
   * Progress events: `SherpaOnnxDocProgress` `{ done, total, phase }`.
   */
  extractDocumentImages(
    source: Object,
    options?: Object | null
  ): Promise<{
    bufferId: string;
    format: string;
    frameCount: number;
  }>;

  /**
   * Get a slice of hypothesis text from an offline text buffer.
   */
  getOfflineTextBufferTextSlice(
    bufferId: string,
    utf16Start: number,
    maxUtf16: number
  ): Promise<string>;

  /**
   * Get a slice of tokens from an offline text buffer.
   */
  getOfflineTextBufferTokensSlice(
    bufferId: string,
    start: number,
    maxCount: number
  ): Promise<string[]>;

  /**
   * Get a slice of timestamps from an offline text buffer.
   */
  getOfflineTextBufferTimestampsSlice(
    bufferId: string,
    start: number,
    maxCount: number
  ): Promise<number[]>;

  /**
   * Get a slice of durations from an offline text buffer.
   */
  getOfflineTextBufferDurationsSlice(
    bufferId: string,
    start: number,
    maxCount: number
  ): Promise<number[]>;

  /**
   * Get a slice of spatial spans from an offline text buffer (OCR / text-layer).
   * Each element is a Fabric-safe map matching {@link TextSpatialSpan}.
   */
  getOfflineTextBufferSpatialSpansSlice(
    bufferId: string,
    start: number,
    maxCount: number
  ): Promise<
    Array<{
      utf16Start: number;
      utf16End: number;
      level: string;
      sourceImageBufferId?: string;
      frameIndex: number;
      quad: number[];
      confidence?: number;
      origin: string;
      pageNumber?: number;
      ptsUs?: number;
      pageWidth?: number;
      pageHeight?: number;
      sectionIndex?: number;
      href?: string;
    }>
  >;

  /**
   * Get the language string from an offline text buffer.
   */
  getOfflineTextBufferLang(bufferId: string): Promise<string>;

  /**
   * Get the emotion string from an offline text buffer.
   */
  getOfflineTextBufferEmotion(bufferId: string): Promise<string>;

  /**
   * Get the event string from an offline text buffer.
   */
  getOfflineTextBufferEvent(bufferId: string): Promise<string>;

  /**
   * Get a slice of partial text from a live text buffer (debug/UI).
   */
  getLiveTextBufferPartialSlice(
    liveBufferId: string,
    utf16Start: number,
    maxUtf16: number
  ): Promise<string>;

  /** Replace the current live text partial (public data-level write API). */
  setLiveTextBufferPartial(liveBufferId: string, text: string): Promise<void>;

  /** Append text to the current live text partial (public data-level write API). */
  appendLiveTextBufferPartial(
    liveBufferId: string,
    text: string
  ): Promise<void>;

  /** Commit a text segment to a live text buffer. */
  appendLiveTextSegment(
    liveBufferId: string,
    text: string,
    tokens?: string[],
    timestampsUs?: number[],
    meta?: Object
  ): Promise<{ segmentIndex: number }>;

  /** Read committed text segments from a live text buffer by index window. */
  getLiveTextBufferSegments(
    liveBufferId: string,
    startIndex: number,
    maxCount: number,
    options: {
      includeTokens?: boolean;
      includeTimestamps?: boolean;
      includeMeta?: boolean;
    }
  ): Promise<{
    segments: Array<{
      text: string;
      source: string;
      segmentIndex: number;
      tokens?: string[];
      timestampsUs?: number[];
      startTimeUs?: number;
      meta?: Object;
    }>;
  }>;

  /** Return number of committed segments currently retained in the live segment log. */
  getLiveTextBufferSegmentCount(liveBufferId: string): Promise<number>;

  // ==================== Segmentation Engine Core ====================

  /** Attach a segmentation engine to a live text/audio buffer. */
  attachSegmentationEngine(
    bufferId: string,
    domain: 'text' | 'speech',
    policy: Object
  ): Promise<{
    engineId: string;
    attachedBufferId: string;
    domain: 'text' | 'speech';
    policy: Object;
    state: 'active' | 'detached';
    totalSegmentsCommitted: number;
    lastSegmentId?: string;
    segmentBufferId?: string;
  }>;

  /** Detach a segmentation engine and optionally flush final pending data. */
  detachSegmentationEngine(
    engineId: string,
    flushFinal?: boolean
  ): Promise<void>;

  /** Get segmentation engine runtime info. */
  getSegmentationEngineInfo(engineId: string): Promise<{
    engineId: string;
    attachedBufferId: string;
    domain: 'text' | 'speech';
    policy: Object;
    state: 'active' | 'detached';
    totalSegmentsCommitted: number;
    lastSegmentId?: string;
    segmentBufferId?: string;
  }>;

  /** One-shot offline segmentation pass. */
  segmentOfflineBuffer(
    bufferId: string,
    domain: 'text' | 'speech',
    policy: Object
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    segmentCount?: number;
    sourceAudioBufferId?: string;
    segments?: Array<{
      segmentId: string;
      startOffset: number;
      endOffset: number;
      reason: string;
      source: string;
      text: string;
    }>;
  }>;

  // ==================== Pipeline Segment Buffers ====================

  createLiveSegmentBuffer(options: {
    sourceAudioBufferId?: string;
    maxSegments?: number;
    spoolingMode?: string;
    spoolingPath?: string;
    spoolingTemporary?: boolean;
    spoolingThresholdBytes?: number;
    /** When true, emit `pipelineLiveSegmentAppended` for each new segment. */
    emitSegmentAppendedEvents?: boolean;
    /** Optional throttle (ms) for segment-appended events. */
    segmentEventMinIntervalMs?: number;
  }): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    segmentCount?: number;
    totalSegmentsWritten?: number;
    sourceAudioBufferId?: string;
    spoolMode?: string;
    spoolEnabled?: boolean;
    spoolReady?: boolean;
    spoolBytes?: number;
    spoolPath?: string;
  }>;

  createEmptyOfflineSegmentBuffer(options: {
    sourceAudioBufferId?: string;
  }): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    segmentCount?: number;
    sourceAudioBufferId?: string;
  }>;

  appendLiveSegment(
    liveBufferId: string,
    kind: 'speech' | 'alignment' | 'diarization',
    sourceAudioBufferId: string,
    startSample: number,
    endSample: number,
    sampleRate: number,
    durationUs?: number,
    confidence?: number,
    /**
     * Strict payload contract (validated in JS/native):
     * - kind='speech': payload.source must be one of
     *   'vad' | 'stt' | 'tts' | 'sid' | 'pyannote' | 'languageId' | 'audioTagging' | 'manual'
     *   - source='vad' -> allowed keys: source, engine, decision, score
     *   - source='stt' -> allowed keys: source, transcript, tokenCount, isFinal
     *   - source='tts' -> allowed keys: source, text, chunkIndex, isFinalChunk
     *   - source='sid' -> allowed keys: source, speakerName (string | null)
     *   - source='pyannote' -> allowed keys: source
     *   - source='languageId' -> allowed keys: source, lang, confidence?
     *   - source='audioTagging' -> allowed keys: source, primaryName?, events?
     *   - source='manual' -> allowed keys: source
     * - kind='alignment': strict alignment payload contract
     * - kind='diarization': payload.source='diarization', speaker (number)
     */
    payload?: Object
  ): Promise<{ segmentId: string; segmentIndex: number }>;

  finalizeLiveSegmentBuffer(liveBufferId: string): Promise<void>;

  createOfflineSegmentBufferFromLive(
    liveBufferId: string,
    mode?: string
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    segmentCount?: number;
    sourceAudioBufferId?: string;
  }>;

  populateOfflineSegmentBufferIfEmpty(
    targetBufferId: string,
    liveBufferId: string,
    mode?: string
  ): Promise<void>;

  getPipelineSegmentBufferInfo(bufferId: string): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    segmentCount?: number;
    totalSegmentsWritten?: number;
    sourceAudioBufferId?: string;
    spoolMode?: string;
    spoolEnabled?: boolean;
    spoolReady?: boolean;
    spoolBytes?: number;
    spoolPath?: string;
  }>;

  getOfflineSegmentBufferSegments(
    bufferId: string,
    start?: number,
    maxCount?: number
  ): Promise<{
    segments: Array<{
      id: string;
      kind: 'speech' | 'alignment';
      sourceAudioBufferId: string;
      startSample: number;
      endSample: number;
      sampleRate: number;
      durationUs: number;
      confidence?: number;
      reason?: string;
      source?: string;
      createdAtMs?: number;
      payload?: Object;
    }>;
  }>;

  getLiveSegmentBufferSegments(
    liveBufferId: string,
    startIndex: number,
    maxCount: number
  ): Promise<{
    segments: Array<{
      id: string;
      kind: 'speech' | 'alignment';
      sourceAudioBufferId: string;
      startSample: number;
      endSample: number;
      sampleRate: number;
      durationUs: number;
      confidence?: number;
      reason?: string;
      source?: string;
      createdAtMs?: number;
      payload?: Object;
    }>;
  }>;

  getLiveSegmentBufferSegmentCount(liveBufferId: string): Promise<number>;

  releasePipelineSegmentBuffer(bufferId: string): Promise<void>;

  // ==================== Segment Link Maps ====================

  createSegmentLinkMap(options: {
    textBufferId?: string;
    audioBufferId?: string;
  }): Promise<{ linkMapId: string }>;

  addSegmentLink(
    linkMapId: string,
    link: {
      textSegmentId: string;
      speechSegmentId: string;
      linkType: string;
      confidence?: number;
      meta?: Object;
    }
  ): Promise<{
    linkId: string;
    textSegmentId: string;
    speechSegmentId: string;
    linkType: string;
    confidence?: number;
    meta?: Object;
  }>;

  addSegmentLinks(
    linkMapId: string,
    links: Array<{
      textSegmentId: string;
      speechSegmentId: string;
      linkType: string;
      confidence?: number;
      meta?: Object;
    }>
  ): Promise<{
    links: Array<{
      linkId: string;
      textSegmentId: string;
      speechSegmentId: string;
      linkType: string;
      confidence?: number;
      meta?: Object;
    }>;
  }>;

  removeSegmentLink(linkMapId: string, linkId: string): Promise<void>;

  getSpeechSegmentsForText(
    linkMapId: string,
    textSegmentId: string
  ): Promise<{
    links: Array<{
      linkId: string;
      textSegmentId: string;
      speechSegmentId: string;
      linkType: string;
      confidence?: number;
      meta?: Object;
    }>;
  }>;

  getTextSegmentsForSpeech(
    linkMapId: string,
    speechSegmentId: string
  ): Promise<{
    links: Array<{
      linkId: string;
      textSegmentId: string;
      speechSegmentId: string;
      linkType: string;
      confidence?: number;
      meta?: Object;
    }>;
  }>;

  getAllSegmentLinks(
    linkMapId: string,
    startIndex?: number,
    maxCount?: number
  ): Promise<{
    links: Array<{
      linkId: string;
      textSegmentId: string;
      speechSegmentId: string;
      linkType: string;
      confidence?: number;
      meta?: Object;
    }>;
  }>;

  getSegmentLinkCount(linkMapId: string): Promise<number>;

  getSegmentLinkMapInfo(linkMapId: string): Promise<{
    linkMapId: string;
    linkCount: number;
    textBufferId?: string;
    audioBufferId?: string;
  }>;

  releaseSegmentLinkMap(linkMapId: string): Promise<void>;

  // ==================== VAD Methods ====================

  initializeVad(
    instanceId: string,
    options: VadInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
  }>;

  startVadPipeline(
    instanceId: string,
    audioInBufferId: string,
    segmentOutBufferId: string,
    options?: Object
  ): Promise<{ pipelineId: string }>;

  runVadOffline(
    instanceId: string,
    audioInBufferId: string,
    segmentOutBufferId: string,
    options?: Object
  ): Promise<{
    chunksProcessed: number;
    unitsRead: number;
    unitsWritten: number;
    segmentCount: number;
    speechDurationUs: number;
  }>;

  flushVad(pipelineId: string): Promise<void>;

  resetVad(pipelineId: string): Promise<void>;

  stopVadPipeline(pipelineId: string): Promise<void>;

  getVadPipelineStatus(pipelineId: string): Promise<{
    pipelineId: string;
    isRunning: boolean;
    isFlushing: boolean;
    queueDepth: number;
    chunksProcessed: number;
    unitsRead: number;
    unitsWritten: number;
    error: string | null;
    errorCode?: string | null;
    errorProvider?: string | null;
    errorBuffer?: {
      bufferId: string;
      bufferRole: string;
      bufferKind: string;
    } | null;
  }>;

  isVadSpeechDetected(instanceId: string): Promise<boolean>;

  destroyVad(instanceId: string): Promise<void>;

  // ==================== TTS Methods ====================

  /**
   * Initialize Text-to-Speech (TTS) with model directory.
   * @param instanceId - Unique ID for this engine instance (from createTts)
   * @param options - Flat init options (see `buildTtsInitBridgeOptions` in ttsNativeBridge.ts).
   * @returns Object with success boolean, array of detected models (each with type and modelDir), sampleRate/numSpeakers on success, and optional error when success is false.
   */
  initializeTts(
    instanceId: string,
    options: TtsInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    /** Present when success is false (native structured failure). */
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    sampleRate: number;
    numSpeakers: number;
    /** False when the engine cannot convert plain text to tokens (no lexicon). */
    acceptsText: boolean;
  }>;

  /**
   * Detect TTS model type and structure without initializing the engine.
   * Uses the same native file-based detection as initializeTts.
   * For Kokoro multi-language models, also returns `lexiconLanguages` (`{ id, path }[]`) from detected lexicon files.
   * Note: this is the raw native bridge shape; JS facade `tts/detectTtsModel` narrows `modelType` to `TtsModelType`.
   * @param modelDir - Absolute path to extracted model directory, or empty string when using `assetName` only (catalog hints).
   * @param assetName - Release asset stem / folder basename (e.g. vits-piper-en_US-lessac-medium), or null/empty when scanning `modelDir` only.
   * @param modelType - Optional: explicit type or 'auto' (default)
   * @returns Object with success, detectedModels, modelType, optional lexiconLanguages, optional name-derived languages/quantization/sizeTier, and optional detectionSources.
   */
  detectTtsModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    /** Present when success is false (or native included a message). */
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    /** Detected lexicon files (`lexicon.txt`, `lexicon-*.txt`). Use ids with init `lexiconLanguageId`. */
    lexiconLanguages?: Array<{ id: string; path: string }>;
    /** Structured language rows from native detect (catalog SSOT). */
    languages?: NativePublicLanguageRow[];
    /** fp16, int8, int8-quantized, unknown — from name heuristics. */
    quantization?: string;
    /** tiny, small, medium, large, unknown — from name heuristics. */
    sizeTier?: string;
    /** Speaker count from model files (no engine load); omitted when unknown. */
    numSpeakers?: number;
    /** Optional trace strings from native (see DetectionSource in src/types/modelDetect.ts). */
    detectionSources?: string[];
    /** Resolved non-empty path keys from native file-based detection. */
    paths?: Object;
  }>;

  /**
   * Update TTS model parameters by re-initializing with stored config.
   * @param instanceId - Unique ID for this engine instance
   * @param noiseScale - Optional noise scale override
   * @param noiseScaleW - Optional noise scale W override
   * @param lengthScale - Optional length scale override
   * @returns Object with success, detectedModels, sampleRate, numSpeakers on success, and optional error when success is false.
   */
  updateTtsParams(
    instanceId: string,
    noiseScale?: number | null,
    noiseScaleW?: number | null,
    lengthScale?: number | null
  ): Promise<{
    success: boolean;
    /** Present when success is false (native structured failure). */
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    sampleRate: number;
    numSpeakers: number;
    /** False when the engine cannot convert plain text to tokens (no lexicon). */
    acceptsText: boolean;
  }>;

  /**
   * Synthesize speech from a text buffer into an audio buffer (buffer-to-buffer pipeline).
   * The audioOut buffer must be empty (created via createEmptyOfflineAudioBuffer).
   * Its sampleRate must match the model output rate (strict, no resampling).
   * @param instanceId - TTS engine instance ID
   * @param textInBufferId - Offline text buffer ID (input text source)
   * @param audioOutBufferId - Empty offline audio buffer ID (output target)
   * @param options - Synthesis options (sid, speed, voiceClone, etc.)
   */
  synthesizeTts(
    instanceId: string,
    textInBufferId: string,
    audioOutBufferId: string,
    options?: Object
  ): Promise<void>;

  /**
   * Stop a running `synthesizeTts` call by the `operationId` passed in its options.
   * The model stops at its next chunk boundary and that call rejects with
   * `TTS_CANCELLED`; the output buffer stays empty. Unknown ids are ignored.
   */
  cancelTtsSynthesis(operationId: string): Promise<void>;

  // ==================== Alignment / Subtitle Methods ====================

  /**
   * Create (or re-init) an alignment engine. With `options.modelDir` (auto) or `options.modelPaths`
   * (custom) the engine owns its alignment model (an ONNX Runtime session, built here under
   * `options.provider` with `options.numThreads`: unset, 0 or negative lets ONNX Runtime choose, a
   * value that is not whole is invalid) until `destroyAlignment`; without them the
   * engine runs the modes that need no model. One native call: the shared resolve (rows, kind,
   * detection with `options.quantization`, custom path validation) runs before anything is
   * released. Initializing an id that already exists is a re-init (the old model is released
   * before the new one loads). Rejects like the other engines' init: `ALIGNMENT_INVALID_ARGUMENT` /
   * `ALIGNMENT_PROVIDER_FAILED` (phase `init`) / `ALIGNMENT_INIT_FAILED` / `ALIGNMENT_OUT_OF_MEMORY`
   * / `ALIGNMENT_INSTANCE_BUSY`, each init failure with `userInfo.attempts`. A vocabulary that
   * cannot be read or is not a usable vocabulary is an `ALIGNMENT_INIT_FAILED` (empty attempts),
   * not a silent switch to the English defaults. Resolves with the model facts, `vocabPath`
   * included (the vocabulary the detection found, for the romanizer profile).
   */
  initializeAlignment(
    instanceId: string,
    /**
     * {@link AlignmentInitBridgeOptions}. Declared `Object` so the iOS bridge gets an
     * `NSDictionary`.
     */
    options: Object
  ): Promise<{
    instanceId: string;
    hasModel: boolean;
    /** Absolute path of the vocab.json in use; empty / absent when the engine uses the English defaults. */
    vocabPath?: string;
    /** Execution provider that runs: the bare name of the attempt that created the model (cpu, coreml, ...). Set with a model. */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
  }>;

  /**
   * Destroy, deferred-free: the id is gone at once, a native call that runs keeps its engine and
   * finishes (the model is freed when it returns); a call that has not started, or starts later,
   * rejects with `ALIGNMENT_INSTANCE_NOT_FOUND`, on both platforms. Never waits and is never
   * `ALIGNMENT_INSTANCE_BUSY`. The JS engine waits for its own calls before it calls this. An
   * unknown id resolves; a blank id is `ALIGNMENT_INVALID_ARGUMENT`.
   */
  destroyAlignment(instanceId: string): Promise<void>;

  /**
   * Standalone offline alignment from pipeline buffers (all modes).
   *
   * - `instanceId`: the engine from `initializeAlignment` (its model serves `accurate`)
   * - `textInBufferId`: offline text buffer (`txt_off_*`)
   * - `audioInBufferId`: offline audio buffer (`off_*`)
   * - `segmentOutBufferId`: caller-provided offline segment buffer (`seg_off_*`)
   *
   * Text/audio buffers are read-only; alignment writes only into `segmentOutBufferId`.
   */
  alignOfflineTextToAudio(
    instanceId: string,
    textInBufferId: string,
    audioInBufferId: string,
    segmentOutBufferId: string,
    mode: 'proportional' | 'estimated' | 'accurate' | 'vad',
    granularity: 'sentence' | 'word' | 'character',
    options?: Object
  ): Promise<{
    outputSegmentBufferId: string;
    segmentsWritten: number;
  }>;

  /**
   * Accurate alignment on a single PCM slice with the engine's model.
   * Used by `asr_mediated` to align each linker-assigned anchor slice.
   */
  alignAccurateFromPcm(
    instanceId: string,
    text: string,
    pcm: {
      audioBufferId: string;
      startSample: number;
      sampleCount: number;
    },
    sampleRate: number,
    granularity: 'sentence' | 'word' | 'character',
    language?: string
  ): Promise<{
    subtitles: Array<{
      text: string;
      start: number;
      end: number;
    }>;
    timingMode: string;
  }>;

  /**
   * Forced CTC alignment on a single PCM slice + text window with the engine's model.
   * Used by `chunked_forced_ctc` to advance a cursor across anchors.
   */
  alignAccurateForcedCtcFromPcm(
    instanceId: string,
    windowText: string,
    pcm: {
      audioBufferId: string;
      startSample: number;
      sampleCount: number;
    },
    sampleRate: number,
    granularity: 'sentence' | 'word',
    language?: string
  ): Promise<{
    tokens: Array<{
      text: string;
      startMs: number;
      endMs: number;
    }>;
    consumedTokenCount: number;
    diagnostics?: {
      ctcBlankRatio?: number;
      framesProcessed?: number;
    };
  }>;

  detectAlignmentModel(
    modelDir: string,
    modelType?: string,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    paths?: {
      model?: string;
      vocab?: string;
    };
    /** Raw heuristic language tags from folder name (catalog). */
    languages?: NativePublicLanguageRow[];
    /** fp16, int8, int8-quantized, unknown — from name heuristics. */
    quantization?: string;
    /** Optional trace strings from native (see DetectionSource). */
    detectionSources?: string[];
  }>;

  // ==================== TTS Runtime Methods ====================

  /**
   * Create a standalone PCM player session.
   * @param playerId - Unique session ID (generated by JS)
   * @param audioBufferId - Pipeline audio buffer ID to play from
   * @param volume - Volume scale [0, 1]
   * @param startAtUs - Start position in microseconds, clamped to the
   *   playable range. A negative value (`-1`) means "not set": offline
   *   buffers start at 0, live buffers at the cursor's default position.
   * @param autoplay - `true` starts playback at once; `false` creates the
   *   player paused at `startAtUs` (`resumePcmPlayer` starts it).
   */
  createPcmPlayer(
    playerId: string,
    audioBufferId: string,
    volume: number,
    startAtUs: number,
    autoplay: boolean
  ): Promise<void>;

  /** List available output devices for PCM playback routing. */
  listAvailableOutputDevices(): Promise<
    Array<{
      id: string;
      name: string;
      kind: string;
      selected: boolean;
      default: boolean;
      canSelect: boolean;
    }>
  >;

  /**
   * Pause a PCM player session. Buffered samples are retained.
   * @param playerId - Player session ID
   */
  pausePcmPlayer(playerId: string): Promise<void>;

  /**
   * Resume a paused PCM player session.
   * @param playerId - Player session ID
   */
  resumePcmPlayer(playerId: string): Promise<void>;

  /**
   * Seek a PCM player to a position in microseconds.
   * @param playerId - Player session ID
   * @param positionUs - Target position in microseconds
   */
  seekPcmPlayer(playerId: string, positionUs: number): Promise<void>;

  /**
   * Restart a PCM player from the beginning.
   * @param playerId - Player session ID
   */
  restartPcmPlayer(playerId: string): Promise<void>;

  /**
   * The player's state (`playing`, `paused`, `ended`) and playback position
   * in microseconds.
   * @param playerId - Player session ID
   */
  getPcmPlayerStatus(playerId: string): Promise<{
    playerId: string;
    bufferId: string;
    state: string;
    positionUs: number;
  }>;

  /**
   * Destroy a PCM player session and release native resources.
   * @param playerId - Player session ID
   */
  destroyPcmPlayer(playerId: string): Promise<void>;

  /**
   * Get the sample rate of the initialized TTS model.
   * @param instanceId - Unique ID for this engine instance
   * @returns Sample rate in Hz
   */
  getTtsSampleRate(instanceId: string): Promise<number>;

  /**
   * Get the number of speakers/voices available in the model.
   * @param instanceId - Unique ID for this engine instance
   * @returns Number of speakers (0 or 1 for single-speaker models)
   */
  getTtsNumSpeakers(instanceId: string): Promise<number>;

  /**
   * Release TTS resources.
   * @param instanceId - Unique ID for this engine instance
   */
  destroyTts(instanceId: string): Promise<void>;

  // ==================== Speech Enhancement Methods ====================

  detectEnhancementModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    isStreaming?: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    languages?: NativePublicLanguageRow[];
    quantization?: string;
    detectionSources?: string[];
    paths?: {
      model?: string;
      enrollModel?: string;
      chunkModel?: string;
    };
  }>;

  /**
   * Source separation model detection: Spleeter (vocals + accompaniment) or UVR (single ONNX).
   * Offline only — no streaming layout.
   */
  detectSeparationModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    languages?: NativePublicLanguageRow[];
    quantization?: string;
    detectionSources?: string[];
    paths?: {
      vocals?: string;
      accompaniment?: string;
      model?: string;
    };
  }>;

  /**
   * Speaker embedding model detection: wespeaker / 3d-speaker / nemo.
   * Offline only — no streaming layout.
   */
  detectSpeakerEmbeddingModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    isStreaming?: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    languages?: NativePublicLanguageRow[];
    quantization?: string;
    detectionSources?: string[];
    paths?: {
      model?: string;
    };
  }>;

  /**
   * Speaker diarization segmentation model detection: pyannote / reverb.
   * Offline only — prefers model.onnx over model.int8.onnx.
   */
  detectDiarizationModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    isStreaming?: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    languages?: NativePublicLanguageRow[];
    quantization?: string;
    detectionSources?: string[];
    paths?: {
      model?: string;
      metadata?: string;
    };
  }>;

  /**
   * Spoken language identification (SLID) model detection: Whisper multilingual.
   * Offline only.
   */
  detectLanguageIdModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    isStreaming?: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    languages?: NativePublicLanguageRow[];
    quantization?: string;
    detectionSources?: string[];
    paths?: {
      encoder?: string;
      decoder?: string;
    };
  }>;

  /** Online keyword spotting transducer model detection. */
  detectKwsModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    isStreaming?: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    languages?: NativePublicLanguageRow[];
    quantization?: string;
    detectionSources?: string[];
    paths?: {
      encoder?: string;
      decoder?: string;
      joiner?: string;
      tokens?: string;
      keywords?: string;
    };
  }>;

  /** Offline audio tagging model detection (zipformer / CED + labels CSV). */
  detectAudioTaggingModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    isStreaming?: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    languages?: NativePublicLanguageRow[];
    quantization?: string;
    detectionSources?: string[];
    paths?: {
      model?: string;
      labels?: string;
    };
  }>;

  /** Initialize an offline audio tagging engine instance. */
  initializeAudioTagging(
    instanceId: string,
    options: AudioTaggingInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    error?: string;
    modelType?: string;
  }>;

  /**
   * Run offline audio tagging on an offline audio buffer (`off_*`).
   * @param topK - Optional override; omit/null to use engine default from init.
   * @param startSample - Optional start sample index (inclusive); both start/end or neither.
   * @param endSample - Optional end sample index (exclusive).
   */
  tagAudioOffline(
    instanceId: string,
    audioBufferId: string,
    topK?: number | null,
    startSample?: number | null,
    endSample?: number | null
  ): Promise<AudioTaggingProcessNativeResult>;

  /** Release an audio tagging engine instance. Idempotent when the id is absent. */
  destroyAudioTagging(instanceId: string): Promise<void>;

  /**
   * Start a live-offline Audio Tagging pipeline.
   * Commits primary event names (+ meta top-K) into a live text buffer;
   * optionally labels a live segment buffer.
   */
  startAudioTaggingOfflineLivePipeline(
    instanceId: string,
    audioInLiveBufferId: string,
    textOutLiveBufferId: string,
    options: {
      attachedSegmentationEngineId: string;
      segmentLiveBufferId: string;
      targetSegmentLiveBufferId?: string | null;
      topK?: number | null;
    }
  ): Promise<{ pipelineId: string }>;

  /** Initialize a native keyword spotter. */
  initializeKws(
    instanceId: string,
    options: KwsInitBridgeOptions
  ): Promise<{
    success: boolean;
    error?: string;
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
  }>;

  /**
   * Start native streaming KWS pipeline: live audio buffer → live text buffer.
   * Optional `keywords` overrides the pack keywords file for this stream only.
   */
  startKwsPipeline(
    instanceId: string,
    audioInLiveBufferId: string,
    textOutLiveBufferId: string,
    chunkSize?: number,
    keywords?: string
  ): Promise<{ pipelineId: string }>;

  /** Release a native keyword spotter. Idempotent when the id is absent. */
  destroyKws(instanceId: string): Promise<void>;

  /**
   * Initialize Spoken Language Identification (SLID) engine instance.
   * @param instanceId - Unique ID for this engine instance
   * @param options - Whisper model paths and runtime settings
   */
  initializeLanguageId(
    instanceId: string,
    options: LanguageIdInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    error?: string;
  }>;

  /**
   * Run offline spoken language identification on an offline audio buffer (or sample slice).
   * Monolithic single-pass (<= 30s recommended per slice).
   * @param instanceId - SLID engine instance ID
   * @param audioBufferId - Handle to offline audio buffer (off_...)
   * @param startSample - Optional start sample index (inclusive)
   * @param endSample - Optional end sample index (exclusive)
   */
  identifyLanguageOffline(
    instanceId: string,
    audioBufferId: string,
    startSample?: number | null,
    endSample?: number | null
  ): Promise<LanguageIdProcessNativeResult>;

  /**
   * Release SLID engine instance resources.
   */
  destroyLanguageId(instanceId: string): Promise<void>;

  /**
   * Fast-path native buffer-to-buffer language labeling.
   * Reads speech spans from `segmentsInId`, slices `audioInId`, predicts languages,
   * directly writes LanguageIdSpeechSegmentPayload into `segmentsOutId`, and returns summary stats.
   */
  labelLanguageIdOfflineSegments(
    instanceId: string,
    audioInId: string,
    segmentsInId: string,
    segmentsOutId: string
  ): Promise<LanguageIdLabelNativeResult>;

  /**
   * Start a live-offline Spoken Language Identification pipeline.
   * Commits ISO language codes into a live text buffer; optionally labels a live segment buffer.
   */
  startLanguageIdOfflineLivePipeline(
    instanceId: string,
    audioInLiveBufferId: string,
    textOutLiveBufferId: string,
    options: {
      attachedSegmentationEngineId: string;
      segmentLiveBufferId: string;
      targetSegmentLiveBufferId?: string | null;
    }
  ): Promise<{ pipelineId: string }>;

  initializeDiarization(
    instanceId: string,
    options: DiarizationInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    /** Both models' attempts, in the order they ran; `model` is `segmentation` or `embedding`. */
    providerAttempts?: Array<{
      provider: string;
      model?: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    error?: string;
    errorCode?: string;
    sampleRate?: number;
  }>;

  /**
   * @param operationId - When set, native emits `diarizationProgress` events
   *   `{ operationId, instanceId, fraction, phase, current, total }` while it runs.
   */
  diarizeOffline(
    instanceId: string,
    audioInBufferId: string,
    segmentsOutBufferId: string,
    includeOverlap?: boolean,
    operationId?: string | null
  ): Promise<DiarizationProcessNativeResult>;

  reclusterDiarization(
    instanceId: string,
    numClusters: number,
    threshold: number,
    computeConfidence: boolean
  ): Promise<DiarizationProcessNativeResult>;

  getDiarizationClusterEmbeddings(
    instanceId: string
  ): Promise<Array<{ speaker: number; embedding: number[] }>>;

  cancelDiarization(instanceId: string): Promise<void>;

  destroyDiarization(instanceId: string): Promise<void>;

  initializeStreamingDiarization(
    instanceId: string,
    options: Object
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    error?: string;
    errorCode?: string;
    sampleRate?: number;
    maxSpeakers?: number;
    feedSamples?: number;
    strideSamples?: number;
    latencySeconds?: number;
  }>;

  startStreamingDiarizationPipeline(
    instanceId: string,
    audioInBufferId: string,
    segmentsOutBufferId: string,
    options?: Object
  ): Promise<{ pipelineId: string }>;

  feedStreamingDiarization(
    instanceId: string,
    audioInBufferId: string
  ): Promise<{
    success: boolean;
    error?: string;
    errorCode?: string;
    segments?: Array<{ start: number; end: number; speaker: number }>;
  }>;

  flushStreamingDiarization(instanceId: string): Promise<{
    success: boolean;
    error?: string;
    errorCode?: string;
    segments?: Array<{ start: number; end: number; speaker: number }>;
  }>;

  resetStreamingDiarization(instanceId: string): Promise<void>;

  destroyStreamingDiarization(instanceId: string): Promise<void>;

  initializeSpeakerEmbeddingExtractor(
    instanceId: string,
    options: SpeakerEmbeddingInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    error?: string;
    dim: number;
    modelType?: string;
  }>;

  computeSpeakerEmbeddingOffline(
    instanceId: string,
    audioBufferId: string,
    startSample?: number | null,
    endSample?: number | null,
    operationId?: string | null
  ): Promise<{ embedding: number[] }>;

  /**
   * Cancel a `computeSpeakerEmbeddingOffline` call by its `operationId`. The
   * call rejects with `SPEAKER_EMBEDDING_CANCELLED`. A cancel that arrives
   * first is kept and applied when the call starts.
   */
  cancelSpeakerEmbedding(operationId: string): Promise<void>;

  /**
   * Compute embedding from an offline buffer (optional range) and search the
   * manager in one native call. Empty `name` means no match above threshold.
   */
  identifySpeakerOffline(
    instanceId: string,
    managerId: string,
    audioBufferId: string,
    threshold: number,
    startSample?: number | null,
    endSample?: number | null,
    operationId?: string | null
  ): Promise<{ name: string }>;

  /**
   * Compute embedding from an offline buffer (optional range) and verify against
   * a named enrollment in one native call.
   */
  verifySpeakerOffline(
    instanceId: string,
    managerId: string,
    audioBufferId: string,
    name: string,
    threshold: number,
    startSample?: number | null,
    endSample?: number | null
  ): Promise<{ ok: boolean }>;

  /**
   * Compute embeddings from one or more offline buffers (optional per-item ranges)
   * and `manager.add` in one native call. Returns flattened embeddings (`dim * count`);
   * SID export reads them back via `GetEmbedding` and does not re-add.
   */
  enrollSpeakerOffline(
    instanceId: string,
    managerId: string,
    name: string,
    audioBufferIds: string[],
    startSamples?: Array<number | null> | null,
    endSamples?: Array<number | null> | null
  ): Promise<{ ok: boolean; embeddings: number[] }>;

  /**
   * Fast-path native buffer-to-buffer speaker labeling.
   * Reads speech spans from `segmentsInId`, slices `audioInId`, computes embeddings,
   * searches `managerId`, directly writes SpeakerIdentificationSpeechSegmentPayload into `segmentsOutId`,
   * and returns counts.
   */
  labelSpeakerIdentificationOfflineSegments(
    instanceId: string,
    managerId: string,
    audioInId: string,
    segmentsInId: string,
    segmentsOutId: string,
    threshold: number
  ): Promise<SpeakerIdLabelNativeResult>;

  /**
   * Start a live-offline Speaker Identification pipeline.
   * Labels committed speech spans into a live segment buffer (payload.source = sid).
   */
  startSpeakerIdentificationOfflineLivePipeline(
    instanceId: string,
    managerId: string,
    audioInLiveBufferId: string,
    segmentsOutLiveBufferId: string,
    options: {
      attachedSegmentationEngineId: string;
      segmentLiveBufferId: string;
      threshold: number;
    }
  ): Promise<{ pipelineId: string }>;

  destroySpeakerEmbeddingExtractor(instanceId: string): Promise<void>;

  createSpeakerEmbeddingManager(
    managerId: string,
    dim: number
  ): Promise<{ success: boolean; error?: string }>;

  speakerEmbeddingManagerAdd(
    managerId: string,
    name: string,
    embeddings: number[],
    count: number
  ): Promise<{ ok: boolean }>;

  speakerEmbeddingManagerRemove(
    managerId: string,
    name: string
  ): Promise<{ ok: boolean }>;

  speakerEmbeddingManagerSearch(
    managerId: string,
    embedding: number[],
    threshold: number
  ): Promise<{ name: string }>;

  speakerEmbeddingManagerVerify(
    managerId: string,
    name: string,
    embedding: number[],
    threshold: number
  ): Promise<{ ok: boolean }>;

  speakerEmbeddingManagerContains(
    managerId: string,
    name: string
  ): Promise<{ ok: boolean }>;

  speakerEmbeddingManagerNumSpeakers(managerId: string): Promise<number>;

  speakerEmbeddingManagerAllSpeakerNames(
    managerId: string
  ): Promise<{ names: string[] }>;

  speakerEmbeddingManagerGetEmbedding(
    managerId: string,
    name: string
  ): Promise<{ embedding: number[] | null }>;

  destroySpeakerEmbeddingManager(managerId: string): Promise<void>;

  initializeSeparation(
    instanceId: string,
    options: SeparationInitBridgeOptions
  ): Promise<SeparationInitializeNativeResult>;

  /**
   * @param operationId - When set, native emits `separationProgress` events
   *   `{ operationId, instanceId, done, total }` while the pass runs (upstream chunk
   *   counts, at most about one per percent). The pass itself cannot be cancelled.
   */
  separateOfflineAudioBuffers(
    instanceId: string,
    audioInBufferId: string,
    audioOutBufferIds: string[],
    operationId?: string | null
  ): Promise<void>;

  getSeparationSampleRate(instanceId: string): Promise<number>;

  getSeparationNumStems(instanceId: string): Promise<number>;

  destroySeparation(instanceId: string): Promise<void>;

  /**
   * Start a live-offline Source Separation pipeline (1 live input → N live stem outputs).
   * Restricts evaluator to `continuous_frames` at the JS layer.
   */
  startSeparationOfflineLivePipeline(
    instanceId: string,
    audioInLiveBufferId: string,
    audioOutLiveBufferIds: string[],
    options: {
      attachedSegmentationEngineId: string;
      segmentLiveBufferId: string;
    }
  ): Promise<{ pipelineId: string }>;

  detectVadModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    isStreaming?: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    languages?: NativePublicLanguageRow[];
    quantization?: string;
    detectionSources?: string[];
    paths?: {
      model?: string;
    };
  }>;

  /**
   * Punctuation model detection: offline (CT-Transformer) vs online (CNN-BiLSTM + bpe.vocab).
   * `isStreaming` is true when native detection resolves an online-compatible CNN-BiLSTM layout.
   */
  detectPunctuationModel(
    modelDir: string,
    assetName: string | null,
    modelType?: string | null,
    quantization?: string | null
  ): Promise<{
    success: boolean;
    isStreaming?: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    languages?: NativePublicLanguageRow[];
    quantization?: string;
    detectionSources?: string[];
    paths?: {
      ct_transformer?: string;
      cnn_bilstm?: string;
      bpe_vocab?: string;
    };
  }>;

  /**
   * Unified model detection: runs TTS→STT→VAD→Punctuation→Enhancement→Alignment
   * in one native call (first hit wins). Used by `detectModel` in JS.
   */
  detectModel(
    modelDir: string,
    assetName: string | null,
    quantization?: string | null
  ): Promise<UnifiedDetectNativeResult>;

  /** Batch unified detection; one native round-trip for all inputs. */
  detectModelsBatch(
    inputs: ReadonlyArray<{
      modelDir?: string;
      assetName?: string | null;
      quantization?: string | null;
    }>
  ): Promise<UnifiedDetectNativeResult[]>;

  /** Runtime validation of resolved custom-init path maps (C++ validate-* tables). */
  validateCustomModelPaths(
    category: string,
    modelType: string,
    paths: Object
  ): Promise<{
    ok: boolean;
    error?: string;
    missingRequired?: string[];
  }>;

  /** Schema for custom-init UI: path keys from native C++ requirement tables. */
  getCustomModelPathRequirements(
    category: string,
    modelType: string
  ): Promise<{
    fields: Array<{
      key: string;
      required: boolean;
      kind: 'file' | 'dir';
    }>;
  }>;

  /**
   * Load sherpa-onnx `OfflinePunctuation` (CT-Transformer). Uses native detect with
   * `ct_transformer` only (no online/CNN auto-pick).
   */
  initializePunctuation(
    instanceId: string,
    options: PunctuationInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
  }>;

  /**
   * Read full text from `textIn` offline buffer, run offline punctuation, write to empty `textOut`.
   */
  punctuateOfflineTextBuffers(
    instanceId: string,
    textInBufferId: string,
    textOutBufferId: string,
    textInputNormalization?: string
  ): Promise<{ processingTimeMs: number }>;

  /**
   * Punctuate a plain string into caller-owned `textOut` (same populate rules as `punctuate`).
   */
  punctuateOfflineString(
    instanceId: string,
    plain: string,
    textOutBufferId: string,
    textInputNormalization?: string
  ): Promise<{ processingTimeMs: number }>;

  /** Release native `OfflinePunctuation` for this instance. */
  destroyPunctuation(instanceId: string): Promise<void>;

  /**
   * Load sherpa-onnx `OnlinePunctuation` (CNN-BiLSTM + bpe.vocab).
   */
  initializeStreamingPunctuation(
    instanceId: string,
    options: PunctuationInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
  }>;

  /** Punctuate one committed live-text chunk with an existing OnlinePunctuation instance. */
  processStreamingPunctuationChunk(
    instanceId: string,
    text: string,
    textInputNormalization?: string
  ): Promise<{ punctuatedText: string; processingTimeMs: number }>;

  /** Release native `OnlinePunctuation` for this instance. */
  destroyStreamingPunctuation(instanceId: string): Promise<void>;

  // ==================== Punctuation Pipeline ====================

  /**
   * Start a live-offline punctuation pipeline: a segmentation engine drives the
   * live text input buffer, and offline punctuation runs per committed text segment.
   */
  startPunctuationOfflineLivePipeline(
    instanceId: string,
    textInLiveBufferId: string,
    textOutLiveBufferId: string,
    options: {
      attachedSegmentationEngineId: string;
      segmentLiveBufferId: string;
      textInputNormalization?: string;
    }
  ): Promise<{ pipelineId: string }>;

  /**
   * Start a live-offline TTS pipeline: a segmentation engine drives the
   * live text input buffer, and offline TTS synthesizes each committed text segment,
   * writing audio chunks to the live audio output buffer.
   *
   * See: docs/migration/liveOverload/sub-05-tts-live-overload.md
   */
  startTtsOfflineLivePipeline(
    instanceId: string,
    textInLiveBufferId: string,
    audioOutLiveBufferId: string,
    options: {
      attachedSegmentationEngineId: string;
      /** Present when speech-domain segmentation mirrors into seg_live_*; omitted for text-domain engines. */
      segmentLiveBufferId?: string;
      sid?: number;
      speed?: number;
      lang?: string;
      numSteps?: number;
      silenceScale?: number;
      phonemeCodepoints?: Object;
      tokens?: Object;
      referenceAudioBufferId?: string;
      referenceText?: string;
    }
  ): Promise<{ pipelineId: string }>;

  startStreamingPunctuationPipeline(
    instanceId: string,
    inputBufferId: string,
    outputBufferId: string,
    textInputNormalization?: string
  ): Promise<{ pipelineId: string }>;

  initializeEnhancement(
    instanceId: string,
    options: EnhancementInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    error?: string;
    detectedModels: Array<{ type: string; modelDir: string }>;
    modelType?: string;
    sampleRate?: number;
  }>;

  enhanceOfflineAudioBuffers(
    instanceId: string,
    audioInBufferId: string,
    audioOutBufferId: string
  ): Promise<void>;

  enhancementSetVoiceSample(
    instanceId: string,
    bufferId: string
  ): Promise<void>;

  getEnhancementSampleRate(instanceId: string): Promise<number>;

  destroyEnhancement(instanceId: string): Promise<void>;

  initializeStreamingEnhancement(
    instanceId: string,
    options: EnhancementInitBridgeOptions
  ): Promise<{
    /** Execution provider that runs: the bare name of the attempt that created the engine (cpu, coreml, ...). */
    executionProvider?: string;
    providerAttempts?: Array<{
      provider: string;
      outcome: string;
      reason?: string;
      message?: string;
      durationMs: number;
    }>;
    success: boolean;
    error?: string;
    modelType?: string;
    sampleRate?: number;
    frameShiftInSamples?: number;
  }>;

  destroyStreamingEnhancement(instanceId: string): Promise<void>;

  // ==================== Enhancement Pipeline ====================

  startEnhancementPipeline(
    instanceId: string,
    inputBufferId: string,
    outputBufferId: string
  ): Promise<{ pipelineId: string }>;

  // ==================== Streaming Pipeline Control (generic) ====================

  stopStreamingPipeline(pipelineId: string): Promise<void>;

  flushStreamingPipeline(pipelineId: string): Promise<void>;

  resetStreamingPipeline(pipelineId: string): Promise<void>;

  getStreamingPipelineStatus(pipelineId: string): Promise<{
    pipelineId: string;
    isRunning: boolean;
    chunksProcessed: number;
    unitsRead: number;
    unitsWritten: number;
    error: string | null;
    errorCode?: string | null;
    errorProvider?: string | null;
  }>;

  // ==================== File I/O ====================

  /**
   * Copy file from source to destination.
   * @param source - Serialized FileSource (ReadableMap with `kind` discriminator)
   * @param destination - Serialized FileDestination (ReadableMap with `kind` discriminator)
   * @param overwrite - Overwrite existing file at destination
   * @param createParentDirectories - Create parent dirs for fs/app destinations
   * @param operationId - Unique ID for progress events and cancellation
   * @returns { bytesCopied: number, outputKind: string, outputPath: string }
   */
  copyFile(
    source: Object,
    destination: Object,
    overwrite: boolean,
    createParentDirectories: boolean,
    operationId: string
  ): Promise<{
    bytesCopied: number;
    outputKind: string;
    outputPath: string;
  }>;

  /**
   * Read a whole file as text. Reads and decodes natively on a background thread, so the
   * text reaches JS as one string (no base64 / `Buffer` round trip on the JS thread).
   * A leading UTF-8 byte order mark is removed. Rejects with `FILEIO_NOT_FOUND` when the
   * source does not exist and `FILEIO_READ_FAILED` when it cannot be read or is not valid UTF-8.
   */
  readText(source: Object, encoding: string): Promise<string>;

  /**
   * Write text to a destination.
   * @returns { outputKind: string, outputPath: string }
   */
  saveText(
    text: string,
    destination: Object,
    encoding: string,
    overwrite: boolean
  ): Promise<{
    outputKind: string;
    outputPath: string;
  }>;

  /**
   * Open the system share sheet for one or more file sources.
   * `options`: `{ mimeType?: string; title?: string; anchor?: { x, y, width, height } }`.
   * Resolves `{ completed: boolean | null; activityType: string | null }`: on iOS when the
   * sheet is closed, on Android once the chooser is shown (`completed: null`).
   */
  shareFiles(sources: Object[], options: Object): Promise<Object>;

  /**
   * Cancel an in-progress file I/O operation by operationId.
   */
  cancelFileIO(operationId: string): Promise<void>;

  /**
   * Configure FileIO stream-materialize cache (`fileio_nofd`).
   * `noFdCache.maxBytes` integer > 0; `noFdCache.maxAgeMs` integer >= 0.
   */
  configureFileIO(options?: Object): Promise<void>;

  // ==================== Helper - Assets ====================

  /**
   * Resolve a bundled app asset relative path to an absolute filesystem path.
   * Android materializes APK assets into the app sandbox; iOS locates the bundle
   * resource (or a cached copy under Documents/models).
   *
   * Used internally when {@link FileSource} uses `app:apkAsset` or `app:appBundle`.
   * Apps should pass {@link bundledModelFileSource} into feature APIs instead of
   * calling this directly.
   *
   * @param relativePath - Relative path within bundled assets (e.g. `models/my-model`)
   */
  resolveBundledAssetPath(relativePath: string): Promise<string>;

  /**
   * List all model folders in the assets/models directory.
   * Scans the platform-specific model directory and returns folder names.
   *
   * @returns Array of model info objects found in assets/models/ (Android) or bundle models/ (iOS)
   *
   * @example
   * ```typescript
   * import { bundledModelFileSource, detectSttModel } from 'react-native-sherpa-onnx/utils';
   *
   * const folders = await listAssetModels();
   * for (const model of folders) {
   *   const detection = await detectSttModel({
   *     source: bundledModelFileSource(`models/${model.folder}`),
   *   });
   *   console.log(model.folder, detection);
   * }
   * ```
   */
  listAssetModels(): Promise<
    Array<{
      folder: string;
      hint:
        | 'stt'
        | 'tts'
        | 'alignment'
        | 'enhancement'
        | 'vad'
        | 'kws'
        | 'audiotagging'
        | 'diarization'
        | 'speakerembedding'
        | 'unknown';
    }>
  >;

  /**
   * List model folders under a specific filesystem path.
   * When recursive is true, returns relative folder paths under the base path.
   */
  listModelsAtPath(
    path: string,
    recursive: boolean
  ): Promise<
    Array<{
      folder: string;
      hint:
        | 'stt'
        | 'tts'
        | 'alignment'
        | 'enhancement'
        | 'vad'
        | 'kws'
        | 'audiotagging'
        | 'diarization'
        | 'speakerembedding'
        | 'unknown';
    }>
  >;

  /**
   * Returns the filesystem path to shipped model archives for an on-demand pack/tag,
   * or null if not available yet. Android: PAD pack; iOS: ODR tag (e.g. core_models).
   */
  getAssetPackPath(packName: string): Promise<string | null>;

  /**
   * Request download of an on-demand pack (Android PAD) or ODR tag (iOS).
   */
  fetchAssetPack(packName: string): Promise<boolean>;

  /**
   * Fetch if needed and resolve when the pack/tag is ready.
   * Emits {@code sherpaAssetPackDeliveryProgress} during download.
   * @param stallTimeoutMs Native stall watchdog in ms (no byte progress). Typical default 60000.
   */
  ensureAssetPackReady(
    packName: string,
    stallTimeoutMs: number
  ): Promise<{
    packName: string;
    status: string;
    bytesDownloaded: number;
    totalBytes: number;
    errorCode: number;
  }>;

  /**
   * Current on-demand delivery state (PAD / ODR progress and errors).
   */
  getAssetPackState(packName: string): Promise<{
    packName: string;
    status: string;
    bytesDownloaded: number;
    totalBytes: number;
    errorCode: number;
  }>;

  /**
   * After extraction: remove Android PAD pack from device, or end iOS ODR access (cache may evict).
   * @returns 0 on success.
   */
  removeAssetPack(packName: string): Promise<number>;

  /**
   * iOS ODR delivery snapshot: `tag` + `resolvedModelsPath`; extra fields in DEBUG native builds.
   * Android: tag + null path. Use extraction APIs to list archives under the models path.
   */
  listOdrDeliverySnapshot(tag: string): Promise<{
    tag: string;
    resolvedModelsPath: string | null;
    expectedModelsPath?: string;
    bundleSubdirectory?: string;
    directoryProbe?: {
      path: string;
      exists: boolean;
      isDirectory: boolean;
      entryCount: number;
      entries: string[];
    };
  }>;

  /**
   * Read the contents of a text file from the bundled assets (Android) or main bundle (iOS).
   * @param assetPath The relative path to the asset file (e.g., 'model_licenses/asr-models-license-status.csv')
   * @returns Resolves with the string content of the file or rejects if the file cannot be read.
   */
  readAssetFileAsUtf8(assetPath: string): Promise<string>;

  // ==================== Helper - Extraction ====================

  /**
   * Pre-extract integrity probe (stat + libarchive open + first header).
   * Does not extract. Pass `expectedBytes` > 0 to fail when on-disk size is smaller.
   */
  probeArchive(
    sourcePath: string,
    expectedBytes?: number | null
  ): Promise<{
    ok: boolean;
    fileSize: number;
    format?: string;
    code?: string;
    message?: string;
  }>;

  /**
   * Extract a tar archive (.tar.bz2, .tar.zst, etc.) from a filesystem path. Native layer auto-detects format.
   *
   * @param skipEntries - 0 for a fresh run; for resume, pass `lastEntryIndex + 1` from a paused result.
   * @param operationId - Unique ID for this extraction; use with `cancelExtraction` and progress events.
   *
   * **Android:** When `showNotificationsEnabled` is true (default), a system notification shows progress.
   * **iOS:** Notification parameters are accepted but have no effect.
   */
  extractArchive(
    sourcePath: string,
    targetPath: string,
    force: boolean,
    skipEntries: number,
    operationId: string,
    showNotificationsEnabled?: boolean,
    notificationTitle?: string,
    notificationText?: string,
    /** When true, skip native pre-extract integrity probe. Default false. */
    skipIntegrityProbe?: boolean
  ): Promise<ExtractArchiveResult>;

  /**
   * Extract from an Android APK asset path (PAD APK_ASSETS). Not supported on iOS (resolves to failure).
   * Same `skipEntries` / `operationId` semantics as `extractArchive`.
   */
  extractArchiveFromAsset(
    assetPath: string,
    targetPath: string,
    force: boolean,
    skipEntries: number,
    operationId: string,
    showNotificationsEnabled?: boolean,
    notificationTitle?: string,
    notificationText?: string
  ): Promise<ExtractArchiveResult>;

  /**
   * Cancel an extraction for the given `operationId`: a running one resolves `paused`, and so does
   * one that was called but has not started yet (`lastEntryIndex = skipEntries - 1`). A cancel of an
   * id that is not running (finished or never called) is ignored.
   */
  cancelExtraction(operationId: string): Promise<void>;

  /**
   * Android only: immediate asset paths under an APK prefix (e.g. `models/foo.tar.zst`).
   * Extraction layer; not tied to PAD pack names.
   */
  listApkAssetPaths(assetPrefix: string): Promise<string[]>;

  /**
   * Compute SHA-256 of a file and return the hex digest.
   */
  computeFileSha256(filePath: string): Promise<string>;

  /**
   * Remove a file, a symbolic link or a directory with everything below it, never following a
   * symbolic link (a link is removed, not what it points to). The SDK's one delete of model and
   * download paths. Resolves also when nothing is there; rejects with FILEIO_INVALID_ARGUMENT,
   * FILEIO_PERMISSION_DENIED or FILEIO_WRITE_FAILED (the first failing entry). A path with a NUL
   * character, or an empty one, or one ending in `.` / `..`, rejects with FILEIO_INVALID_ARGUMENT.
   *
   * @internal Used by the SDK's own download code; not part of the public API.
   */
  removeFileTree(path: string): Promise<void>;

  // ==================== Helper - Audio save ====================

  /**
   * Save a pipeline audio buffer to an encoded file via AudioEncodeSession.
   * File-backed inputs are decoded via AudioDecodeSession first.
   * Direct PCM inputs are fed to the encoder in chunks without decode.
   *
   * @param bufferId - "off_*" or "live_*" (must be finalized if live)
   * @param destination - Serialized FileDestination
   * @param format - Target format string (wav, mp3, flac, etc.)
   * @param outputSampleRateHz - 0 = format-dependent default
   * @param bitrate - Target bitrate in kbps (0 = codec default or quality-derived)
   * @param quality - 0=default, 1=low, 2=medium, 3=high
   * @param operationId - For progress/cancel correlation
   */
  saveAudioBufferToFile(
    bufferId: string,
    destination: Object,
    format: string,
    outputSampleRateHz: number,
    bitrate: number,
    quality: number,
    operationId: string,
    /** Optional µs ranges `{fromUs,toUs}`; null/empty = full buffer. */
    ranges?: Array<{ fromUs: number; toUs: number }> | null
  ): Promise<{
    outputKind: string;
    outputPath: string;
  }>;

  /**
   * Encode a source audio file to an output file via AudioDecodeSession → AudioEncodeSession.
   * No buffer registry involvement — direct file-to-file pipeline.
   *
   * @param source - Serialized FileSource
   * @param destination - Serialized FileDestination
   * @param format - Target format string (wav, mp3, flac, etc.)
   * @param outputSampleRateHz - 0 = format-dependent default
   * @param bitrate - Target bitrate in kbps (0 = codec default or quality-derived)
   * @param quality - 0=default, 1=low, 2=medium, 3=high
   * @param operationId - For progress/cancel correlation
   * @param ranges - Optional µs ranges `{fromUs,toUs}`; null/empty = full file
   */
  saveFileAsAudioFile(
    source: Object,
    destination: Object,
    format: string,
    outputSampleRateHz: number,
    bitrate: number,
    quality: number,
    operationId: string,
    ranges?: Array<{ fromUs: number; toUs: number }> | null
  ): Promise<{
    outputKind: string;
    outputPath: string;
  }>;

  /**
   * Cancel a running audio save operation.
   */
  cancelAudioSave(operationId: string): Promise<void>;

  // ==================== FileSource helpers ====================

  /**
   * Return the absolute filesystem path for an {@link AppBaseDir} name.
   * Used by detect utilities to resolve `{ kind: 'app', base, path }` sources.
   *
   * Android: cache -> Context.cacheDir, documents -> filesDir/docs, files -> filesDir,
   *          tmp -> cacheDir/tmp, externalFiles -> getExternalFilesDir(null).
   * iOS:     cache -> NSCachesDirectory, documents -> NSDocumentDirectory,
   *          files -> NSApplicationSupportDirectory, tmp -> NSTemporaryDirectory.
   *          appBundle -> iOS-only main bundle (not a sandbox base dir).
   *
   * Note: `apkAsset` and `appBundle` do not resolve via this method. Use
   * `bundledModelFileSource()` or FileSource `{ kind: 'app', base: 'apkAsset' | 'appBundle', path }`.
   *
   * Rejects with `FILEIO_*` errors (e.g. `FILEIO_UNSUPPORTED_ON_PLATFORM`,
   * `FILEIO_UNSUPPORTED_LOCATION_KIND`, `FILEIO_WRITE_FAILED`, `FILEIO_RESOLVE_FAILED`).
   */
  resolveAppBaseDir(base: string): Promise<string>;

  // ==================== Execution Provider Methods ====================

  /**
   * Return the execution providers of this ONNX Runtime binary, lower case, as the `provider` option names
   * them (e.g. "cpu", "nnapi", "qnn", "xnnpack", "coreml"). One native implementation on both platforms.
   */
  getAvailableProviders(): Promise<string[]>;

  // ==================== Acceleration support (unified format) ====================

  /**
   * Unified acceleration support (the shared native probe): providerCompiled (ORT lists the EP),
   * hasAccelerator (NPU/ANE/GPU present), canInit (a session builds, the EP took a node, the output
   * matches cpu), plus reason/message when canInit is false. All get*Support methods return this shape.
   * Optional modelBase64: the model whose session is probed; if omitted the probe's built-in model is used.
   * Optional provider: `<name>` or `<name>:<file>` (the entries engines take); it must name the probed provider.
   */
  getQnnSupport(
    modelBase64?: string,
    provider?: string
  ): Promise<AccelerationSupport>;
  /**
   * The device facts of the QNN check, read natively once (the same facts the provider pre-check
   * reads): the SoC manufacturer and model (`ro.soc.*`, Android 12+), the API level, and the SoC
   * of the SDK's one SoC table they name with its HTP generation. `getQnnDeviceInfo` judges them.
   */
  getQnnDeviceFacts(): Promise<{
    platform: string;
    androidApi: number;
    socManufacturer: string | null;
    socModel: string | null;
    soc: string | null;
    htpArch: string | null;
    isQualcomm: boolean;
    /** Native judgement: `ok`, `platform`, `soc_unknown`, `not_qualcomm` or `unsupported_soc`. */
    reason: string;
    simulated: boolean;
  }>;

  /**
   * Debug-only QNN simulation (`null` clears): `soc=SM8650;manufacturer=QTI;api=34;runtime=ok`.
   * Resolves whether it is available (a debuggable Android app); false (and a no-op) elsewhere.
   */
  setDebugQnnSimulation(spec: string | null): Promise<boolean>;

  /** The QNN simulation in effect; empty when off. */
  getDebugQnnSimulation(): Promise<string>;

  /**
   * Prepares the process for the QNN runtime: sets ADSP_LIBRARY_PATH (the app's `skelDir`, the
   * app's native library directory, then the system entries) and keeps the Qualcomm libraries
   * loaded. Android only; the device is judged in JS first.
   */
  prepareQnnRuntime(skelDir: string | null): Promise<{
    ok: boolean;
    reason: string;
    message?: string;
    adspLibraryPath?: string;
    backendLoaded?: boolean;
    systemLoaded?: boolean;
    simulated: boolean;
  }>;

  /** Asks the QNN runtime whether a backend and a device can be created. Never exits the process. */
  probeQnnRuntime(): Promise<{
    ok: boolean;
    reason: string;
    message?: string;
    buildId?: string;
    simulated: boolean;
  }>;
  getNnapiSupport(
    modelBase64?: string,
    provider?: string
  ): Promise<AccelerationSupport>;
  getXnnpackSupport(
    modelBase64?: string,
    provider?: string
  ): Promise<AccelerationSupport>;
  getCoreMlSupport(
    modelBase64?: string,
    provider?: string
  ): Promise<AccelerationSupport>;

  // ── Pipeline Audio Session Coordinator ───────────────────────────────

  /** Configure the pipeline audio session coordinator policy. */
  configurePipelineAudioSession(config: {
    keepActiveWhenIdle?: boolean;
  }): Promise<void>;

  /** Set global audio route preference (applied to all active and future sessions). */
  setPipelineAudioRoutePreference(
    inputDeviceId: string | null,
    outputDeviceId: string | null
  ): Promise<void>;

  /** Clear global audio route preference, reverting to system defaults. */
  clearPipelineAudioRoutePreference(): Promise<void>;

  /** Get a snapshot of the current pipeline audio session state. */
  getPipelineAudioSessionState(): Promise<Object>;

  // ── Foreground model file download (HTTP Range resume) ─────────────────

  /**
   * Start downloading a file to [destination]. Emits sherpaForegroundDownload* events.
   * If [destination] already exists, resumes with HTTP Range from file size on disk.
   */
  startForegroundDownload(
    id: string,
    url: string,
    destination: string,
    headers?: Object
  ): Promise<void>;

  /** Pause an active download; partial file is kept for resume. */
  pauseForegroundDownload(id: string): Promise<boolean>;

  /** Resume a download paused in the same app session (in-memory state). */
  resumeForegroundDownload(id: string): Promise<boolean>;

  /** Cancel network activity; does not delete the partial file. */
  cancelForegroundDownload(id: string): Promise<boolean>;

  // ── VideoBuffer ────────────────────────────────────────────────────────

  /**
   * Probe video file duration from container metadata (no index, no HW decode).
   * JS wrapper: `probeVideoFileDuration` from `react-native-sherpa-onnx/videobuffer`.
   */
  probeVideoFileDuration(source: Object): Promise<{
    durationUs: number;
    isExact: boolean;
  }>;

  /**
   * Probe container format and video codec from file content (no VideoBuffer).
   * JS wrapper: `probeVideoFileContainer` from `react-native-sherpa-onnx/videobuffer`.
   */
  probeVideoFileContainer(source: Object): Promise<{
    inputFormatName: string;
    codecName: string;
    codedWidth: number;
    codedHeight: number;
    audioCodecName?: string;
    /** Upright size, rotation (clockwise degrees) and the declared colour. */
    displayWidth: number;
    displayHeight: number;
    rotation: number;
    color: {
      primaries: number;
      transfer: number;
      matrix: number;
      range: number;
    };
    /** `{ curve, bitDepth, dolbyVision?, masteringDisplay?, contentLight? }` as JSON. */
    colorJson?: string;
  }>;

  /**
   * The size of an export of `options`: `{ maxSide, framing }` with the
   * canvas in the wire format of `exportVideo` (`framing`), against the clip
   * of `bufferId`. Resolves `{ width, height }`.
   * JS wrapper: `getExportOutputSize` from `react-native-sherpa-onnx/videobuffer`.
   */
  getExportOutputSize(
    bufferId: string,
    options?: Object
  ): Promise<{ width: number; height: number }>;

  /**
   * The decoder budget for a stream: `{ codec, width, height, fps }` in,
   * `{ max, hardware, software, byMemory, bytesPerDecoder, memoryBudgetBytes,
   * limitedBy, capacity: { present, instances, fps, source } }` out.
   * JS wrapper: `getMaxConcurrentVideoDecoders` / `getVideoDecoderBudget` from
   * `react-native-sherpa-onnx/videobuffer`.
   */
  getMaxConcurrentVideoDecoders(options: Object): Promise<Object>;

  /**
   * What `exportVideo({ dynamicRange: 'keepHdr' })` can write on this
   * device: `{ hlg, pq, dolbyVision, encoder, reason }`. JS wrapper:
   * `getHdrExportSupport` from `react-native-sherpa-onnx/videobuffer`.
   */
  getHdrExportSupport(): Promise<Object>;

  createOfflineVideoBufferFromFile(
    source: Object,
    options?: Object
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    liveEdgeUs?: number;
    totalFramesWritten?: number;
    ringEvictedFrames?: number;
    hasActiveSpool?: string;
    seekableStartUs?: number;
    seekableEndUs?: number;
    errorCode?: string;
    errorMessage?: string;
  }>;

  createEmptyLiveVideoBuffer(options?: Object): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    liveEdgeUs?: number;
    totalFramesWritten?: number;
    ringEvictedFrames?: number;
    hasActiveSpool?: string;
    seekableStartUs?: number;
    seekableEndUs?: number;
    errorCode?: string;
    errorMessage?: string;
  }>;

  ingestFileToLiveVideoBuffer(
    liveBufferId: string,
    source: Object,
    options?: Object
  ): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    errorCode?: string;
    errorMessage?: string;
  }>;

  finalizeLiveVideoBuffer(liveBufferId: string): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    errorCode?: string;
    errorMessage?: string;
  }>;

  getVideoBufferInfo(bufferId: string): Promise<{
    bufferId: string;
    kind: string;
    state: string;
    frameCount: number;
    liveEdgeUs?: number;
    totalFramesWritten?: number;
    ringEvictedFrames?: number;
    hasActiveSpool?: string;
    seekableStartUs?: number;
    seekableEndUs?: number;
    audioCodec?: string;
    audioDecodable?: string;
    audioSampleRate?: number;
    audioChannels?: number;
    audioStartUs?: number;
    audioDurationUs?: number;
  }>;

  getVideoKeyframeTimes(
    bufferId: string,
    fromUs: number,
    toUs: number,
    maxCount: number
  ): Promise<number[]>;

  releasePipelineVideoBuffer(bufferId: string): Promise<void>;

  createOfflineImageBufferFromVideo(
    bufferId: string,
    options?: Object
  ): Promise<{
    imageBufferId?: string;
    frameCount?: number;
    errorCode?: string;
    errorMessage?: string;
  }>;

  /**
   * exportVideoFrame: the composited still at `ptsUs` on the output timeline
   * of a composition (options: segments as `[from, to, blank]` triples,
   * fromUs, toUs, overlays, maxSide, decodePolicy), rendered on the GPU into
   * a new image buffer.
   */
  renderVideoFrame(
    bufferId: string,
    ptsUs: number,
    options?: Object
  ): Promise<{ imageBufferId: string }>;

  /**
   * renderVideoThumbnails: the composition's frames at `timesUs` (output
   * times; clip times without a composition), rendered small on the GPU into
   * one image buffer (frame i = thumbnail i). Options: segments as
   * `[from, to, blank]` triples, fromUs, toUs, maxSide (default 160),
   * decodePolicy. Resolves `{ imageBufferId, width, height, renderer,
   * decodePath, ms, frames: [{ outPtsUs, sourceFrameIndex, sourcePtsUs }] }`.
   */
  renderVideoThumbnails(
    bufferId: string,
    timesUs: number[],
    options?: Object
  ): Promise<Object>;

  /**
   * HW-transcode a VideoBuffer clip to a FileDestination (mp4/mov/mkv/webm).
   * `destination` is a serialized FileDestination. `options`: codec, bitrate,
   * fromUs, toUs, maxSide, operationId. Returns `{ outputKind, outputPath }`.
   */
  exportVideo(
    bufferId: string,
    destination: Object,
    format: string,
    options?: Object
  ): Promise<{ outputKind: string; outputPath: string; report?: string }>;

  createOfflineAudioBufferFromVideo(
    bufferId: string,
    options?: Object
  ): Promise<{
    bufferId?: string;
    kind?: string;
    state?: string;
    sampleRate?: number;
    channelCount?: number;
    numSamples?: number;
    durationUs?: number;
    storageKind?: string;
    mediaStartUs?: number;
    sourceCodec?: string;
    sourceSampleRate?: number;
    sourceChannels?: number;
    errorCode?: string;
    errorMessage?: string;
  }>;

  configureCodecs(options?: Object): Promise<void>;
  getCodecInfo(): Promise<string>;

  /** Resolves with the media time of the tap's PCM sample 0 (`mediaStartUs`, µs). */
  startLiveVideoAudioTap(
    videoBufferId: string,
    liveAudioBufferId: string,
    targetSampleRateHz: number
  ): Promise<{ mediaStartUs: number }>;
  stopLiveVideoAudioTap(videoBufferId: string): Promise<void>;

  createVideoPreviewPlayer(bufferId: string, options?: Object): Promise<Object>;
  /**
   * The composition a preview plays (segments as `[fromUs, toUs, blankUs]`
   * triples, overlays like `exportVideo`'s, `audio`: `track` | `none` | `mix`).
   * Also the update while it plays. Returns the new snapshot.
   */
  videoPreviewSetComposition(
    playerId: string,
    composition: Object
  ): Promise<Object>;
  videoPreviewPlay(playerId: string, requestId: string): Promise<void>;
  videoPreviewPause(playerId: string, requestId: string): Promise<void>;
  videoPreviewSeek(
    playerId: string,
    positionUs: number,
    mode: string,
    relative: boolean,
    requestId: string
  ): Promise<Object>;
  videoPreviewSeekToLiveEdge(
    playerId: string,
    requestId: string
  ): Promise<Object>;
  videoPreviewStepFrame(
    playerId: string,
    direction: number,
    requestId: string
  ): Promise<Object>;
  videoPreviewSetVolume(playerId: string, volume: number): Promise<void>;
  videoPreviewSetMuted(playerId: string, muted: boolean): Promise<void>;
  videoPreviewSetLoop(playerId: string, loop: boolean): Promise<void>;
  getVideoPreviewPlayerStatus(playerId: string): Promise<Object>;
  /**
   * Reads back the compositor preview's last presented canvas into a new
   * image buffer. `options.compareTo`: an image buffer id to measure the
   * difference against. Resolves `{ imageBufferId, width, height,
   * sourcePtsUs, sourceFrameIndex, outputPtsUs, psnrDb?, maxError?, meanError? }` or
   * `{ errorCode, message }`.
   */
  videoPreviewCaptureFrame(playerId: string, options: Object): Promise<Object>;
  destroyVideoPreviewPlayer(playerId: string): Promise<void>;

  // ==================== Audio mixer ====================

  /**
   * Prepares a mix plan (`plan` is the wire form from src/audiomix/wire.ts:
   * `{ numbers, strings, files, fileStringIndices }`). Resolves
   * `{ mixerId, sampleRate, channels, durationUs, crossfades }`.
   */
  createAudioMixer(plan: Object): Promise<Object>;
  updateAudioMixer(mixerId: string, plan: Object): Promise<Object>;
  /** `toUs < 0`: to the end. Resolves `{ bufferId }` (an offline AudioBuffer). */
  renderAudioMixerToBuffer(
    mixerId: string,
    fromUs: number,
    toUs: number
  ): Promise<Object>;
  /** `ranges`: `[fromUs, toUs, …]`. Resolves `{ levels: [[peakL, peakR, rmsL, rmsR], …] }`. */
  measureAudioMixer(mixerId: string, ranges: number[]): Promise<Object>;
  /** `play` (opens the output), `pause`, `seek` (µs), `volume` (0..1). Resolves the status. */
  audioMixerCommand(
    mixerId: string,
    command: string,
    arg: number
  ): Promise<Object>;
  getAudioMixerStatus(mixerId: string): Promise<Object>;
  /** `playerId` '' detaches. Resolves the status. */
  attachAudioMixerToPreview(mixerId: string, playerId: string): Promise<Object>;
  destroyAudioMixer(mixerId: string): Promise<void>;

  /**
   * Peaks of one source. `request`: `{ kind, ref?, file?, numbers,
   * operationId }`, see src/audiopeaks/index.ts. Resolves a small description
   * (`peaksId`, `bucketCount`, `bucketUs`, `channels`, `byteLength`, `computeMs`,
   * …); the peaks stay native, `copyAudioPeaksInto` (JSI) reads them.
   */
  computeAudioPeaks(request: Object): Promise<Object>;
  /**
   * Draws a peaks result into an offline image buffer, one frame per tile.
   * `numbers`: `[fromBucket, bucketsPerImage, images, width, height, gain]`;
   * the two colours are the caller's strings, parsed natively.
   */
  renderAudioPeaksImage(
    peaksId: string,
    numbers: number[],
    waveColor: string,
    backgroundColor: string
  ): Promise<Object>;
  cancelAudioPeaks(operationId: string): Promise<void>;
  destroyAudioPeaks(peaksId: string): Promise<void>;
  /** `{ count, bytes }` of the peaks held natively. */
  getAudioPeaksStats(): Promise<Object>;

  /** Required by NativeEventEmitter on RN iOS/Android. */
  addListener(eventName: string): void;
  /** Required by NativeEventEmitter on RN iOS/Android. */
  removeListeners(count: number): void;
}

let SherpaOnnxModule: Spec;
try {
  SherpaOnnxModule = TurboModuleRegistry.getEnforcing<Spec>('SherpaOnnx');
} catch {
  SherpaOnnxModule = new Proxy({} as Spec, {
    get(_target, prop) {
      if (prop === 'then') return undefined;
      return () => {
        throw new Error(
          `[SherpaOnnx] Native module method '${String(
            prop
          )}' called, but native module 'SherpaOnnx' is not available in this environment.`
        );
      };
    },
  });
}

export default SherpaOnnxModule;
