import { AlignmentErrorCode } from './customConfig';
import SherpaOnnx from '../NativeSherpaOnnx';
import { resolveOfflineRunAudioBufferId } from '../audiobuffer/offlineRunId';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import { getOfflineSegmentBufferSegments } from '../segmentbuffer';
import { resolveOfflineSegmentBufferId } from '../segmentbuffer/ids';
import { resolvePipelineTextBufferId } from '../textbuffer/ids';
import { runAccurateAsrMediated } from './asrMediated/driver';
import { runAccurateChunkedForcedCtc } from './chunkedForcedCtc/driver';
import {
  createAlignmentProgressSession,
  type AlignmentProgressSession,
} from './progress';
import type { AlignmentModelProfile } from './modelProfiles';
import type {
  AlignTextToAudioOptions,
  AlignTextToAudioWriteResult,
  AlignmentGranularity,
} from './types';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import type { OfflineSegmentBufferIdSource } from '../segmentbuffer/types';
import type { OfflineTextBufferIdSource } from '../textbuffer/types';
import { sdkError } from '../sdkError';

/**
 * The native side of one engine: its instance id and, when it has a model, the model's
 * transcript profile (language preparation).
 * @internal
 */
export interface AlignmentEngineHandle {
  instanceId: string;
  profile: AlignmentModelProfile | undefined;
}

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
    throw sdkError(
      AlignmentErrorCode.GRANULARITY_INVALID,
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
  throw sdkError(
    AlignmentErrorCode.INVALID_ARGUMENT,
    `Unsupported alignment mode: ${String(mode)}`
  );
}

function emitSingleStepNativeAlignmentStart(
  progressSession: AlignmentProgressSession
): void {
  progressSession.emitStep(0, 1, 0);
}

function buildNativeOptions(
  options: AlignTextToAudioOptions
): Record<string, unknown> {
  const language =
    typeof options.language === 'string' ? options.language.trim() : '';

  if (options.mode === 'accurate') {
    if (options.segmentation?.mode !== 'off' && options.segmentation != null) {
      throw sdkError(
        'ALIGNMENT_INVALID_ARGUMENT',
        'accurate segmentation options are routed by the strategy drivers and cannot be sent through native options directly.'
      );
    }
    return language.length > 0 ? { language } : {};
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
    return { segmentationBufferId };
  }

  return language.length > 0 ? { language } : {};
}

/**
 * Build alignment segments into a caller-provided offline segment buffer.
 */
export async function runAlignTextToAudio(
  engine: AlignmentEngineHandle,
  textIn: OfflineTextBufferIdSource,
  audioIn: OfflineAudioBufferIdSource,
  segmentOut: OfflineSegmentBufferIdSource,
  options: AlignTextToAudioOptions
): Promise<AlignTextToAudioWriteResult> {
  const signal = options.signal;
  throwIfOrchestrationAborted(signal);
  if (options.mode === 'accurate' && options.segmentation?.mode === 'auto') {
    const onProgress = options.onProgress;
    if (engine.profile === undefined) {
      throw sdkError(
        'ALIGNMENT_MODEL_MISSING',
        "mode='accurate' needs the engine's model: pass createAlignment({ model })."
      );
    }
    const native = { instanceId: engine.instanceId, profile: engine.profile };
    if (options.segmentation.mappingStrategy === 'asr_mediated') {
      return runAccurateAsrMediated({
        textIn,
        audioIn,
        segmentOut,
        anchorSegmentBuffer: options.segmentation.anchorSegmentBuffer,
        hypothesisTextBuffer: options.segmentation.asr.hypothesisTextBuffer,
        native,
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
      native,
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
      };
    }
  }

  const textInBufferId = resolvePipelineTextBufferId(textIn);
  const audioInBufferId = resolveOfflineRunAudioBufferId(audioIn);
  const segmentOutBufferId = resolveOfflineSegmentBufferId(segmentOut);

  const nativeOptions = buildNativeOptions(options);

  throwIfOrchestrationAborted(signal);
  emitSingleStepNativeAlignmentStart(progressSession);

  return SherpaOnnx.alignOfflineTextToAudio(
    engine.instanceId,
    textInBufferId,
    audioInBufferId,
    segmentOutBufferId,
    mode,
    granularity,
    nativeOptions
  );
}
