import type { FileSource } from '../fileio/types';
import { assertAlignmentCustomConfig } from './customConfig';
import { runAlignTextToAudio } from './alignTextToAudio';
import type {
  AlignTextToAudioFn,
  AlignTextToAudioOptions,
  AlignTextToAudioWriteResult,
  AlignmentErrorCode,
} from './types';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import type { OfflineSegmentBufferIdSource } from '../segmentbuffer/types';
import type { OfflineTextBufferIdSource } from '../textbuffer/types';
import { sdkError } from '../sdkError';

type AlignmentEngineError = Error & { code: AlignmentErrorCode };

const MODES = new Set(['proportional', 'estimated', 'accurate', 'vad']);
const GRANULARITIES = new Set(['sentence', 'word', 'character']);

function createAlignmentError(
  code: AlignmentErrorCode,
  message: string
): AlignmentEngineError {
  const error = new Error(`${code}: ${message}`) as AlignmentEngineError;
  error.code = code;
  return error;
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value != null;
}

function isFileSource(value: unknown): value is FileSource {
  if (!isRecord(value)) {
    return false;
  }
  const kind = value.kind;
  if (kind === 'fs') {
    return typeof value.path === 'string' && value.path.trim().length > 0;
  }
  if (kind === 'app') {
    return (
      typeof value.base === 'string' &&
      typeof value.path === 'string' &&
      value.path.trim().length > 0
    );
  }
  if (kind === 'contentUri' || kind === 'securityScoped') {
    return typeof value.uri === 'string' && value.uri.trim().length > 0;
  }
  if (kind === 'pad') {
    return (
      typeof value.packName === 'string' &&
      value.packName.trim().length > 0 &&
      typeof value.path === 'string' &&
      value.path.trim().length > 0
    );
  }
  return false;
}

function validateGranularity(
  mode: string,
  granularity: unknown
): asserts granularity is AlignTextToAudioOptions['granularity'] {
  if (granularity == null) {
    return;
  }
  if (typeof granularity !== 'string' || !GRANULARITIES.has(granularity)) {
    throw createAlignmentError(
      'ALIGNMENT_GRANULARITY_INVALID',
      `Unsupported granularity: ${String(granularity)}`
    );
  }
  if (granularity === 'character' && mode !== 'accurate') {
    throw createAlignmentError(
      'ALIGNMENT_GRANULARITY_INVALID',
      "Character granularity is only supported for mode='accurate'."
    );
  }
}

function validateAccurateOptions(options: Record<string, unknown>): void {
  if (options.initMode === 'custom') {
    if (options.modelType !== 'wav2vec2') {
      throw createAlignmentError(
        'ALIGNMENT_MODEL_PATH_INVALID',
        "Accurate custom mode requires modelType: 'wav2vec2'."
      );
    }
    if (!isRecord(options.customConfig)) {
      throw createAlignmentError(
        'ALIGNMENT_MODEL_PATH_INVALID',
        'Accurate custom mode requires customConfig with model: FileSource.'
      );
    }
    try {
      assertAlignmentCustomConfig(options.customConfig);
    } catch (error) {
      throw createAlignmentError(
        'ALIGNMENT_MODEL_PATH_INVALID',
        error instanceof Error ? error.message : String(error)
      );
    }
  } else if (!isFileSource(options.modelSource)) {
    throw createAlignmentError(
      'ALIGNMENT_MODEL_PATH_INVALID',
      'Accurate mode requires modelSource: FileSource.'
    );
  }

  if (options.numThreads !== undefined) {
    const n = options.numThreads;
    if (
      typeof n !== 'number' ||
      !Number.isFinite(n) ||
      !Number.isInteger(n) ||
      n < 1
    ) {
      throw createAlignmentError(
        'ALIGNMENT_OPTIONS_INVALID',
        'numThreads must be an integer >= 1.'
      );
    }
  }

  const segmentation = options.segmentation;
  if (segmentation == null) {
    return;
  }
  if (!isRecord(segmentation)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'options.segmentation must be an object when provided.'
    );
  }

  if (segmentation.mode === 'off') {
    return;
  }
  if (segmentation.mode === 'manual') {
    throw sdkError(
      'SEGMENTATION_POLICY_INVALID',
      'alignment does not support segmentation.mode=manual'
    );
  }
  if (segmentation.mode !== 'auto') {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'accurate segmentation mode must be either off or auto.'
    );
  }

  const granularity = options.granularity;
  if (granularity === 'character') {
    throw createAlignmentError(
      'ALIGNMENT_GRANULARITY_INVALID',
      'Character granularity is not supported when accurate segmentation mode is auto.'
    );
  }

  if (segmentation.anchorSegmentBuffer == null) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'accurate segmentation mode=auto requires segmentation.anchorSegmentBuffer.'
    );
  }

  if (segmentation.mappingStrategy === 'asr_mediated') {
    const asr = segmentation.asr;
    if (!isRecord(asr) || asr.hypothesisTextBuffer == null) {
      throw createAlignmentError(
        'ALIGNMENT_ASR_HYPOTHESIS_MISSING',
        'mappingStrategy=asr_mediated requires segmentation.asr.hypothesisTextBuffer.'
      );
    }
    return;
  }

  if (segmentation.mappingStrategy === 'chunked_forced_ctc') {
    if (segmentation.asr != null) {
      throw createAlignmentError(
        'ALIGNMENT_OPTIONS_INVALID',
        'mappingStrategy=chunked_forced_ctc does not accept segmentation.asr.'
      );
    }
    return;
  }

  throw createAlignmentError(
    'ALIGNMENT_OPTIONS_INVALID',
    'segmentation.mappingStrategy must be asr_mediated or chunked_forced_ctc.'
  );
}

function validateEstimatedOptions(options: Record<string, unknown>): void {
  if (!isRecord(options.chunks)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'mode=estimated requires options.chunks.'
    );
  }
  if (!Array.isArray(options.chunks.segmentSampleCounts)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'mode=estimated requires chunks.segmentSampleCounts[].'
    );
  }
}

function validateVadOptions(options: Record<string, unknown>): void {
  const segmentation = options.segmentation;
  if (!isRecord(segmentation)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'mode=vad requires options.segmentation.'
    );
  }
  if (segmentation.source !== 'vad' || segmentation.segmentBuffer == null) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'mode=vad requires segmentation.source="vad" and segmentation.segmentBuffer.'
    );
  }
}

function validateAlignTextToAudioOptions(
  options: unknown
): asserts options is AlignTextToAudioOptions {
  if (!isRecord(options)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'options must be an object.'
    );
  }

  const mode = options.mode;
  if (typeof mode !== 'string' || !MODES.has(mode)) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      `Unsupported alignment mode: ${String(mode)}`
    );
  }

  if (
    options.onProgress !== undefined &&
    typeof options.onProgress !== 'function'
  ) {
    throw createAlignmentError(
      'ALIGNMENT_OPTIONS_INVALID',
      'options.onProgress must be a function when provided.'
    );
  }

  validateGranularity(mode, options.granularity);

  if (mode === 'proportional') {
    if (options.segmentation != null) {
      const segMode = (options.segmentation as any).mode;
      if (segMode === 'manual') {
        throw sdkError(
          'SEGMENTATION_POLICY_INVALID',
          'alignment does not support segmentation.mode=manual'
        );
      }
      throw createAlignmentError(
        'ALIGNMENT_OPTIONS_INVALID',
        'mode=proportional does not accept segmentation.'
      );
    }
    return;
  }

  if (mode === 'estimated') {
    if (options.segmentation != null) {
      const segMode = (options.segmentation as any).mode;
      if (segMode === 'manual') {
        throw sdkError(
          'SEGMENTATION_POLICY_INVALID',
          'alignment does not support segmentation.mode=manual'
        );
      }
      throw createAlignmentError(
        'ALIGNMENT_OPTIONS_INVALID',
        'mode=estimated does not accept segmentation.'
      );
    }
    validateEstimatedOptions(options);
    return;
  }

  if (mode === 'accurate') {
    validateAccurateOptions(options);
    return;
  }

  if (mode === 'vad') {
    if (options.granularity === 'character') {
      throw createAlignmentError(
        'ALIGNMENT_GRANULARITY_INVALID',
        'mode=vad supports sentence or word granularity only.'
      );
    }
    validateVadOptions(options);
  }
}

export interface AlignmentEngineOptions {
  // Reserved for future engine-level defaults and hooks.
}

export interface AlignmentEngine {
  alignTextToAudio: AlignTextToAudioFn;
  destroy(): Promise<void>;
}

export function createAlignment(
  _options?: AlignmentEngineOptions
): AlignmentEngine {
  let destroyed = false;

  const guardNotDestroyed = () => {
    if (destroyed) {
      throw createAlignmentError(
        'ALIGNMENT_ENGINE_DESTROYED',
        'AlignmentEngine has been destroyed and cannot be reused.'
      );
    }
  };

  const alignTextToAudio: AlignTextToAudioFn = async (
    textIn: OfflineTextBufferIdSource,
    audioIn: OfflineAudioBufferIdSource,
    segmentOut: OfflineSegmentBufferIdSource,
    options: AlignTextToAudioOptions
  ): Promise<AlignTextToAudioWriteResult> => {
    guardNotDestroyed();
    validateAlignTextToAudioOptions(options);

    return runAlignTextToAudio(textIn, audioIn, segmentOut, options);
  };

  return {
    alignTextToAudio,
    async destroy(): Promise<void> {
      destroyed = true;
    },
  };
}
