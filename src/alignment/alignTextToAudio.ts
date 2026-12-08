import SherpaOnnx from '../NativeSherpaOnnx';
import { resolvePipelineAudioBufferId } from '../audiobuffer';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import {
  getOfflineSegmentBufferSegments,
  resolveOfflineSegmentBufferId,
} from '../segmentbuffer';
import { resolvePipelineTextBufferId } from '../textbuffer';
import { runAccurateAsrMediated } from './asrMediated/driver';
import { runAccurateChunkedForcedCtc } from './chunkedForcedCtc/driver';
import {
  createAlignmentProgressSession,
  type AlignmentProgressSession,
} from './progress';
import {
  accurateOptionsToModelConfig,
  resolveAlignmentOnnxPath,
} from './resolveAlignmentOnnxPath';
import type {
  AlignTextToAudioOptions,
  AlignTextToAudioWriteResult,
  AlignmentGranularity,
} from './types';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import type { OfflineSegmentBufferIdSource } from '../segmentbuffer/types';
import type { OfflineTextBufferIdSource } from '../textbuffer/types';
import { sdkError } from '../sdkError';
import { encodeProviderRequest, providerAttemptsOf } from '../provider';

type NativeAlignmentMode = 'proportional' | 'estimated' | 'accurate' | 'vad';
type NativeGranularity = 'sentence' | 'word' | 'character';

function normalizeGranularity(
  granularity: AlignmentGranularity | undefined
): NativeGranularity {
  if (granularity === 'word' || granularity === 'character') {
    return granularity;
  }
  return 'sentence';
}

/**
 * Character granularity requires accurate (CTC) mode.
 */
function assertAlignmentGranularityForMode(
  mode: 'proportional' | 'estimated' | 'aligned' | 'off' | 'vad',
  granularity: AlignmentGranularity
): void {
  if (granularity === 'character' && mode !== 'aligned') {
    throw new Error(
      "Character granularity is only supported when alignment mode is 'accurate' (CTC)."
    );
  }
}

function toNativeMode(
  mode: AlignTextToAudioOptions['mode']
): NativeAlignmentMode {
  if (
    mode === 'proportional' ||
    mode === 'estimated' ||
    mode === 'accurate' ||
    mode === 'vad'
  ) {
    return mode;
  }
  throw new Error(`Unsupported alignment mode: ${String(mode)}`);
}

function emitSingleStepNativeAlignmentStart(
  progressSession: AlignmentProgressSession
): void {
  progressSession.emitStep(0, 1, 0);
}

async function buildNativeOptions(
  options: AlignTextToAudioOptions
): Promise<Record<string, unknown>> {
  const language =
    typeof options.language === 'string' ? options.language.trim() : '';

  if (options.mode === 'accurate') {
    const model = accurateOptionsToModelConfig(options);
    const resolved = await resolveAlignmentOnnxPath(model);
    const provider =
      model.provider !== undefined ? encodeProviderRequest(model.provider) : '';
    const base: Record<string, unknown> = {
      modelPath: resolved.modelPath,
      ...(resolved.vocabPath.length > 0
        ? { vocabPath: resolved.vocabPath }
        : {}),
      ...(language.length > 0 ? { language } : {}),
      ...(provider.length > 0 ? { provider } : {}),
      ...(model.numThreads != null ? { numThreads: model.numThreads } : {}),
    };
    if (options.segmentation?.mode !== 'off' && options.segmentation != null) {
      throw sdkError(
        'ALIGNMENT_OPTIONS_INVALID',
        'accurate segmentation options are routed by the strategy drivers and cannot be sent through native options directly.'
      );
    }
    return base;
  }

  if (options.mode === 'estimated') {
    const segmentSampleCounts = options.chunks.segmentSampleCounts.map(
      (value) => {
        const n = Number(value);
        if (!Number.isFinite(n)) {
          return 0;
        }
        return Math.max(0, Math.round(n));
      }
    );

    return {
      segmentSampleCounts,
      chunks: {
        sampleRate: options.chunks.sampleRate,
        segmentSampleCounts,
      },
      ...(language.length > 0 ? { language } : {}),
    };
  }

  if (options.mode === 'vad') {
    const segmentation = options.segmentation;
    if (!segmentation || segmentation.source !== 'vad') {
      throw sdkError(
        'ALIGNMENT_FAILED',
        'mode=vad requires options.segmentation with source="vad".'
      );
    }
    const segmentationBufferId = resolveOfflineSegmentBufferId(
      segmentation.segmentBuffer
    );
    return {
      segmentationSource: 'vad',
      segmentationBufferId,
    };
  }

  return language.length > 0 ? { language } : {};
}

/**
 * Build alignment segments into a caller-provided offline segment buffer.
 */
export async function runAlignTextToAudio(
  textIn: OfflineTextBufferIdSource,
  audioIn: OfflineAudioBufferIdSource,
  segmentOut: OfflineSegmentBufferIdSource,
  options: AlignTextToAudioOptions
): Promise<AlignTextToAudioWriteResult> {
  const signal = options.signal;
  throwIfOrchestrationAborted(signal);
  if (options.mode === 'accurate' && options.segmentation?.mode === 'auto') {
    const onProgress = options.onProgress;
    const model = accurateOptionsToModelConfig(options);
    if (options.segmentation.mappingStrategy === 'asr_mediated') {
      return runAccurateAsrMediated({
        textIn,
        audioIn,
        segmentOut,
        anchorSegmentBuffer: options.segmentation.anchorSegmentBuffer,
        hypothesisTextBuffer: options.segmentation.asr.hypothesisTextBuffer,
        model,
        granularity: options.granularity === 'word' ? 'word' : 'sentence',
        ...(onProgress ? { onProgress } : {}),
        ...(signal ? { signal } : {}),
        ...(typeof options.language === 'string'
          ? { language: options.language }
          : {}),
      });
    }

    return runAccurateChunkedForcedCtc({
      textIn,
      audioIn,
      segmentOut,
      anchorSegmentBuffer: options.segmentation.anchorSegmentBuffer,
      model,
      granularity: options.granularity === 'word' ? 'word' : 'sentence',
      ...(onProgress ? { onProgress } : {}),
      ...(signal ? { signal } : {}),
      ...(typeof options.language === 'string'
        ? { language: options.language }
        : {}),
    });
  }

  const progressSession = createAlignmentProgressSession(options.onProgress);

  const mode = toNativeMode(options.mode);
  const granularity = normalizeGranularity(options.granularity);
  const normalizedMode = mode === 'accurate' ? 'aligned' : mode;
  assertAlignmentGranularityForMode(normalizedMode, granularity);
  if (mode === 'vad' && granularity === 'character') {
    throw sdkError(
      'ALIGNMENT_FAILED',
      'mode=vad supports only sentence or word granularity.'
    );
  }
  if (options.mode === 'vad') {
    const segmentation = options.segmentation;
    if (!segmentation || segmentation.source !== 'vad') {
      throw sdkError(
        'ALIGNMENT_FAILED',
        'mode=vad requires options.segmentation with source="vad".'
      );
    }
    const anchors = await getOfflineSegmentBufferSegments(
      segmentation.segmentBuffer,
      0,
      4096
    );
    const speechAnchorCount = anchors.filter(
      (it) => it.kind === 'speech'
    ).length;
    if (speechAnchorCount === 0) {
      return {
        outputSegmentBufferId: resolveOfflineSegmentBufferId(segmentOut),
        segmentsWritten: 0,
        sessionCreated: false,
      };
    }
  }

  const textInBufferId = resolvePipelineTextBufferId(textIn);
  const audioInBufferId = resolvePipelineAudioBufferId(audioIn);
  const segmentOutBufferId = resolveOfflineSegmentBufferId(segmentOut);

  const nativeOptions = await buildNativeOptions(options);

  throwIfOrchestrationAborted(signal);
  emitSingleStepNativeAlignmentStart(progressSession);

  const written = await SherpaOnnx.alignOfflineTextToAudio(
    textInBufferId,
    audioInBufferId,
    segmentOutBufferId,
    mode,
    granularity,
    nativeOptions
  );
  const {
    providerAttempts: nativeAttempts,
    sessionCreated: nativeSessionCreated,
    ...rest
  } = written;
  const providerAttempts = providerAttemptsOf({
    providerAttempts: nativeAttempts,
  });
  const sessionCreated = nativeSessionCreated === true;
  return providerAttempts.length > 0
    ? { ...rest, providerAttempts, sessionCreated }
    : { ...rest, sessionCreated };
}
