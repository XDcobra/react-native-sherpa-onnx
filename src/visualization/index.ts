import { NativeEventEmitter, NativeModules } from 'react-native';
import SherpaOnnx from '../NativeSherpaOnnx';
import {
  resolvePipelineAudioBufferId,
  type PipelineAudioBufferIdSource,
} from '../audiobuffer';
import type { FileSource } from '../fileio/types';
import type {
  AudioVisualizationInput,
  AudioVisualizationKind,
  AudioVisualizationOptions,
  AudioVisualizationProfile,
  AudioVisualizationTimeAggregate,
  ComputeAudioVisualizationProfileOptions,
  PersistAudioVisualizationProfile,
  SavedAudioVisualizationRef,
  VisualizationProgressEvent,
  VisualizationProgressPhase,
} from './types';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import { takeVisualizationFrames } from './jsi';
import { saveAudioVisualizationProfile } from './persist';
import { sdkError } from '../sdkError';

const FILE_SOURCE_KINDS = new Set([
  'fs',
  'app',
  'contentUri',
  'securityScoped',
  'pad',
]);

const DEFAULT_KIND: AudioVisualizationKind = 'spectrum_bars';
const DEFAULT_BAR_COUNT = 96;
const DEFAULT_MIN_HZ = 60;
const DEFAULT_TIME_AGGREGATE: AudioVisualizationTimeAggregate = 'max_hold';
const MIN_BAR_COUNT = 8;
const MAX_BAR_COUNT = 512;
const MIN_MIN_HZ = 10;
const MIN_FRAME_COUNT = 8;
const MAX_FRAME_COUNT = 512;
const MIN_FRAME_DURATION_US = 50_000;
const MAX_FRAME_DURATION_US = 10_000_000;
const DEFAULT_FRAME_DURATION_US = 500_000;
const MAX_FRAME_PAYLOAD_FLOATS = 131_072;

let visualizationProgressOpCounter = 0;

type NativeSubscription = { remove: () => void };

function parseVisualizationProgressPhase(
  value: unknown
): VisualizationProgressPhase | null {
  if (value === 'decode' || value === 'analysis') {
    return value;
  }
  return null;
}

function mapNativeVisualizationProgressEvent(
  raw: Record<string, unknown>
): VisualizationProgressEvent | null {
  const phase = parseVisualizationProgressPhase(raw.phase);
  if (!phase) {
    return null;
  }
  const phasePercent =
    typeof raw.phasePercent === 'number' && Number.isFinite(raw.phasePercent)
      ? Math.max(0, Math.min(1, raw.phasePercent))
      : 0;
  const event: VisualizationProgressEvent = { phase, phasePercent };
  if (
    typeof raw.framesDecoded === 'number' &&
    Number.isFinite(raw.framesDecoded)
  ) {
    event.framesDecoded = Math.max(0, Math.trunc(raw.framesDecoded));
  }
  if (
    typeof raw.totalFramesEstimate === 'number' &&
    Number.isFinite(raw.totalFramesEstimate)
  ) {
    event.totalFramesEstimate = Math.max(
      0,
      Math.trunc(raw.totalFramesEstimate)
    );
  }
  if (
    typeof raw.stftWindowsDone === 'number' &&
    Number.isFinite(raw.stftWindowsDone)
  ) {
    event.stftWindowsDone = Math.max(0, Math.trunc(raw.stftWindowsDone));
  }
  if (
    typeof raw.stftWindowsTotal === 'number' &&
    Number.isFinite(raw.stftWindowsTotal)
  ) {
    event.stftWindowsTotal = Math.max(0, Math.trunc(raw.stftWindowsTotal));
  }
  return event;
}

function isPlainObject(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value != null && !Array.isArray(value);
}

function isFileSource(value: unknown): value is FileSource {
  if (!isPlainObject(value)) {
    return false;
  }
  const kind = value.kind;
  return typeof kind === 'string' && FILE_SOURCE_KINDS.has(kind);
}

function assertLiveHandle(value: string): string {
  const id = value.trim();
  if (!id.startsWith('live_')) {
    throw sdkError(
      'AUDIO_VISUALIZATION_INVALID_INPUT',
      'live handle must start with live_'
    );
  }
  return id;
}

function normalizeInput(input: AudioVisualizationInput): {
  kind: 'file' | 'offline' | 'live';
  source?: FileSource;
  bufferId?: string;
  handle?: string;
} {
  if (isPlainObject(input) && typeof input.kind === 'string') {
    if (input.kind === 'file') {
      const source = input.source;
      if (!isFileSource(source)) {
        throw sdkError(
          'AUDIO_VISUALIZATION_INVALID_INPUT',
          'file input requires a valid FileSource'
        );
      }
      return {
        kind: 'file',
        source,
      };
    }

    if (input.kind === 'offline') {
      const source = input.buffer as PipelineAudioBufferIdSource;
      const bufferId = resolvePipelineAudioBufferId(source);
      if (!bufferId.startsWith('off_')) {
        throw sdkError(
          'AUDIO_VISUALIZATION_INVALID_INPUT',
          'offline input requires an off_ buffer id'
        );
      }
      return {
        kind: 'offline',
        bufferId,
      };
    }

    if (input.kind === 'live') {
      return {
        kind: 'live',
        handle: assertLiveHandle(String(input.handle ?? '')),
      };
    }

    if (isFileSource(input)) {
      return {
        kind: 'file',
        source: input,
      };
    }
  }

  if (isFileSource(input)) {
    return {
      kind: 'file',
      source: input,
    };
  }

  const id = resolvePipelineAudioBufferId(input as PipelineAudioBufferIdSource);
  if (id.startsWith('off_')) {
    return {
      kind: 'offline',
      bufferId: id,
    };
  }
  if (id.startsWith('live_')) {
    return {
      kind: 'live',
      handle: id,
    };
  }

  throw sdkError(
    'AUDIO_VISUALIZATION_INVALID_INPUT',
    'expected FileSource, off_ buffer, or live_ handle'
  );
}

function normalizePositiveNumber(
  value: number | undefined,
  fallback: number,
  min: number
): number {
  if (value == null) {
    return fallback;
  }
  if (!Number.isFinite(value)) {
    throw sdkError(
      'AUDIO_VISUALIZATION_INVALID_OPTIONS',
      'expected finite number'
    );
  }
  return Math.max(min, value);
}

function normalizeFiniteNonNegative(
  value: number | undefined,
  fallback: number
): number {
  if (value == null) {
    return fallback;
  }
  if (!Number.isFinite(value)) {
    throw sdkError(
      'AUDIO_VISUALIZATION_INVALID_OPTIONS',
      'expected finite number'
    );
  }
  return Math.max(0, value);
}

function toUnitFloat(value: unknown): number {
  if (typeof value !== 'number' || !Number.isFinite(value)) {
    return 0;
  }
  if (value <= 0) {
    return 0;
  }
  if (value >= 1) {
    return 1;
  }
  return value;
}

type NativeVisualizationOptions = {
  kind: AudioVisualizationKind;
  barCount: number;
  minHz: number;
  maxHz: number;
  timeAggregate: AudioVisualizationTimeAggregate;
  includeTimeline: boolean;
  maxAnalysisDurationUs: number;
  levelsMaxStftFrames: number;
  analysisSampleRateHz: number;
  frameCount?: number;
  frameDurationUs?: number;
};

const MIN_ANALYSIS_SAMPLE_RATE_HZ = 4000;
const MAX_ANALYSIS_SAMPLE_RATE_HZ = 96000;

function normalizeOptions(
  options: AudioVisualizationOptions | undefined
): NativeVisualizationOptions {
  const kind = options?.kind ?? DEFAULT_KIND;
  if (kind !== DEFAULT_KIND) {
    throw sdkError(
      'AUDIO_VISUALIZATION_INVALID_OPTIONS',
      `unsupported kind ${kind}`
    );
  }

  const requestedBarCount = Math.trunc(options?.barCount ?? DEFAULT_BAR_COUNT);
  const barCount = Math.max(
    MIN_BAR_COUNT,
    Math.min(MAX_BAR_COUNT, requestedBarCount)
  );

  const minHz = normalizePositiveNumber(
    options?.minHz,
    DEFAULT_MIN_HZ,
    MIN_MIN_HZ
  );
  const maxHzRaw = options?.maxHz;
  const maxHz =
    maxHzRaw == null
      ? 0
      : Math.max(
          minHz + 1,
          normalizePositiveNumber(maxHzRaw, 0, MIN_MIN_HZ + 1)
        );

  const timeAggregate = options?.timeAggregate ?? DEFAULT_TIME_AGGREGATE;
  if (timeAggregate !== 'max_hold' && timeAggregate !== 'mean') {
    throw sdkError(
      'AUDIO_VISUALIZATION_INVALID_OPTIONS',
      'timeAggregate must be max_hold or mean'
    );
  }

  const requestedFrameCount =
    options?.frameCount != null
      ? Math.trunc(normalizeFiniteNonNegative(options.frameCount, 0))
      : null;
  const hasExplicitFrameCount =
    requestedFrameCount != null && requestedFrameCount > 0;
  const hasFrameDuration = options?.frameDurationUs != null;
  const includeTimeline =
    options?.includeTimeline === true ||
    hasExplicitFrameCount ||
    hasFrameDuration;

  let frameCount: number | undefined;
  let frameDurationUs: number | undefined;

  if (includeTimeline) {
    if (hasExplicitFrameCount) {
      frameCount = requestedFrameCount!;
      if (frameCount < MIN_FRAME_COUNT || frameCount > MAX_FRAME_COUNT) {
        throw sdkError(
          'AUDIO_VISUALIZATION_INVALID_OPTIONS',
          'frameCount must be between 8 and 512'
        );
      }
      if (frameCount * barCount > MAX_FRAME_PAYLOAD_FLOATS) {
        throw sdkError(
          'AUDIO_VISUALIZATION_PAYLOAD_TOO_LARGE',
          'frameCount * barCount exceeds 131072'
        );
      }
    } else {
      frameDurationUs = normalizePositiveNumber(
        options?.frameDurationUs,
        DEFAULT_FRAME_DURATION_US,
        1
      );
      if (
        frameDurationUs < MIN_FRAME_DURATION_US ||
        frameDurationUs > MAX_FRAME_DURATION_US
      ) {
        throw sdkError(
          'AUDIO_VISUALIZATION_INVALID_OPTIONS',
          'frameDurationUs must be between 50000 and 10000000'
        );
      }
    }
  }

  const maxAnalysisDurationUs = normalizeFiniteNonNegative(
    options?.maxAnalysisDurationUs,
    0
  );

  const levelsMaxStftFrames = includeTimeline
    ? 0
    : Math.max(
        64,
        Math.min(
          4096,
          options?.levelsMaxStftFrames != null
            ? Math.trunc(
                normalizePositiveNumber(options.levelsMaxStftFrames, 1024, 1)
              )
            : 1024
        )
      );

  const analysisSampleRateHzRaw = options?.analysisSampleRateHz;
  const analysisSampleRateHz =
    analysisSampleRateHzRaw == null || analysisSampleRateHzRaw === 0
      ? 0
      : Math.trunc(normalizePositiveNumber(analysisSampleRateHzRaw, 0, 1));
  if (
    analysisSampleRateHz > 0 &&
    (analysisSampleRateHz < MIN_ANALYSIS_SAMPLE_RATE_HZ ||
      analysisSampleRateHz > MAX_ANALYSIS_SAMPLE_RATE_HZ)
  ) {
    throw sdkError(
      'AUDIO_VISUALIZATION_INVALID_OPTIONS',
      `analysisSampleRateHz must be 0 (source rate) or between ${MIN_ANALYSIS_SAMPLE_RATE_HZ} and ${MAX_ANALYSIS_SAMPLE_RATE_HZ}`
    );
  }

  const nativeOptions: Record<string, unknown> = {
    kind,
    barCount,
    minHz,
    maxHz,
    timeAggregate,
    includeTimeline,
    maxAnalysisDurationUs,
    levelsMaxStftFrames,
    analysisSampleRateHz,
  };
  if (frameCount != null) {
    nativeOptions.frameCount = frameCount;
    nativeOptions.frameDurationUs = 0;
  } else if (frameDurationUs != null) {
    nativeOptions.frameDurationUs = frameDurationUs;
  }
  return nativeOptions as NativeVisualizationOptions;
}

/**
 * Compute a spectrum-bars visualization profile from a file, offline buffer, or live handle.
 * When `options.persist` is set, the profile is also written and `saved` is returned.
 * @throws {Error} `AUDIO_VISUALIZATION_INVALID_INPUT` — input is not a FileSource, `off_*` buffer, or `live_*` handle.
 * @throws {Error} `AUDIO_VISUALIZATION_INVALID_OPTIONS` — options are out of range or unsupported.
 * @throws {Error} `AUDIO_VISUALIZATION_PAYLOAD_TOO_LARGE` — `frameCount * barCount` exceeds 131072.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — pipeline buffer id is malformed.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — buffer was released while computing.
 * @throws {Error} `AUDIO_BUFFER_SOURCE_MODIFIED` — buffer source file was modified while computing.
 * @throws {Error} `ORCHESTRATION_CANCELLED` (`name: 'AbortError'`) — `options.signal` aborted before the native call or before `persist` writes.
 */
export async function computeAudioVisualizationProfile(
  input: AudioVisualizationInput,
  options: AudioVisualizationOptions & {
    persist: PersistAudioVisualizationProfile;
  }
): Promise<AudioVisualizationProfile & { saved: SavedAudioVisualizationRef }>;
export async function computeAudioVisualizationProfile(
  input: AudioVisualizationInput,
  options?: AudioVisualizationOptions
): Promise<AudioVisualizationProfile>;
export async function computeAudioVisualizationProfile(
  input: AudioVisualizationInput,
  options?: ComputeAudioVisualizationProfileOptions
): Promise<
  | AudioVisualizationProfile
  | (AudioVisualizationProfile & { saved: SavedAudioVisualizationRef })
> {
  const persist =
    options != null && 'persist' in options ? options.persist : undefined;
  const analysisOptions: AudioVisualizationOptions = { ...(options ?? {}) };
  if ('persist' in analysisOptions) {
    delete (analysisOptions as { persist?: unknown }).persist;
  }

  const normalizedInput = normalizeInput(input);
  const normalizedOptions = normalizeOptions(analysisOptions);
  const onProgress = analysisOptions.onProgress;
  const signal = analysisOptions.signal;
  throwIfOrchestrationAborted(signal);

  const progressOperationId = onProgress
    ? `viz_${Date.now()}_${++visualizationProgressOpCounter}`
    : undefined;

  let progressSubscription: NativeSubscription | null = null;

  try {
    if (onProgress && progressOperationId) {
      const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
      progressSubscription = emitter.addListener(
        'visualizationProgress',
        (event: {
          operationId?: string;
          phase?: string;
          phasePercent?: number;
          framesDecoded?: number;
          totalFramesEstimate?: number;
          stftWindowsDone?: number;
          stftWindowsTotal?: number;
        }) => {
          if (event?.operationId !== progressOperationId) {
            return;
          }
          const mapped = mapNativeVisualizationProgressEvent(
            event as Record<string, unknown>
          );
          if (mapped) {
            onProgress(mapped);
          }
        }
      );
    }

    const nativeOptions: Record<string, unknown> = {
      ...normalizedOptions,
    };
    if (progressOperationId) {
      nativeOptions.progressOperationId = progressOperationId;
    }

    const nativeResult = await SherpaOnnx.computeAudioVisualizationProfile(
      normalizedInput as Object,
      nativeOptions as Object
    );

    const barCount =
      typeof nativeResult?.barCount === 'number' &&
      Number.isFinite(nativeResult.barCount)
        ? Math.max(1, Math.trunc(nativeResult.barCount))
        : normalizedOptions.barCount;

    const sourceLevels = Array.isArray(nativeResult?.levels)
      ? nativeResult.levels
      : [];

    const levels = Array.from({ length: barCount }, (_, i) =>
      toUnitFloat(sourceLevels[i])
    );

    const sampleRate =
      typeof nativeResult?.sampleRate === 'number' &&
      Number.isFinite(nativeResult.sampleRate)
        ? Math.max(0, Math.trunc(nativeResult.sampleRate))
        : 0;

    const durationUs =
      typeof nativeResult?.durationUs === 'number' &&
      Number.isFinite(nativeResult.durationUs)
        ? Math.max(0, nativeResult.durationUs)
        : 0;

    const nativeFrameCount =
      typeof nativeResult?.frameCount === 'number' &&
      Number.isFinite(nativeResult.frameCount)
        ? Math.max(0, Math.trunc(nativeResult.frameCount))
        : 0;

    const frameCount = nativeFrameCount;

    const frameDurationUs =
      frameCount > 0 &&
      typeof nativeResult?.frameDurationUs === 'number' &&
      Number.isFinite(nativeResult.frameDurationUs)
        ? Math.max(0, nativeResult.frameDurationUs)
        : 0;

    const expectedFramesLength = frameCount * barCount;
    let frames: Float32Array | undefined;

    const framesTransferId =
      typeof nativeResult?.framesTransferId === 'string'
        ? nativeResult.framesTransferId.trim()
        : '';

    if (frameCount > 0 && framesTransferId.length > 0) {
      const buffer = takeVisualizationFrames(framesTransferId);
      let data = new Float32Array(buffer);
      if (data.length !== expectedFramesLength) {
        if (data.length > expectedFramesLength) {
          data = data.slice(0, expectedFramesLength);
        } else {
          const padded = new Float32Array(expectedFramesLength);
          padded.set(data);
          data = padded;
        }
      }

      for (let i = 0; i < data.length; i += 1) {
        data[i] = toUnitFloat(data[i]);
      }
      frames = data;
    }

    const profile: AudioVisualizationProfile = {
      kind: DEFAULT_KIND,
      sampleRate,
      durationUs,
      barCount,
      levels,
      frameCount,
      frameDurationUs,
      frames,
    };

    if (persist != null) {
      throwIfOrchestrationAborted(signal);
      const saved = await saveAudioVisualizationProfile(profile, persist);
      return { ...profile, saved };
    }

    return profile;
  } finally {
    progressSubscription?.remove();
  }
}

export {
  loadAudioVisualizationProfile,
  saveAudioVisualizationProfile,
} from './persist';

export type {
  AudioVisualizationInput,
  AudioVisualizationKind,
  AudioVisualizationOptions,
  AudioVisualizationProfile,
  AudioVisualizationProfileFormat,
  AudioVisualizationTimeAggregate,
  ComputeAudioVisualizationProfileOptions,
  LoadAudioVisualizationProfileOptions,
  LoadAudioVisualizationProfileSource,
  PersistAudioVisualizationProfile,
  SavedAudioVisualizationRef,
  VisualizationProgressEvent,
  VisualizationProgressPhase,
} from './types';

export {
  OrchestrationErrorCode,
  isOrchestrationCancelledError,
} from '../pipeline/cancellation';
export type { OrchestrationCancelledError } from '../pipeline/cancellation';
export { VisualizationErrorCode } from './types';
