import { sdkError } from '../../sdkError';
import SherpaOnnx from '../../NativeSherpaOnnx';
import {
  executionProviderOfNativeResult,
  providerAttemptsOfNativeResult,
  sessionCreatedOfNativeResult,
  providerUserInfoOf,
  withoutCodePrefix,
} from '../providerFailure';
import { encodeProviderRequest, type ProviderAttempt } from '../../provider';
import {
  getPipelineAudioBufferInfo,
  resolvePipelineAudioBufferId,
} from '../../audiobuffer';
import type {
  OfflineAudioBufferInfo,
  OfflineAudioBufferIdSource,
} from '../../audiobuffer/types';
import {
  appendLiveSegment,
  createEmptyLiveSegmentBuffer,
  finalizeLiveSegmentBuffer,
  getOfflineSegmentBufferSegments,
  getPipelineSegmentBufferInfo,
  populateOfflineSegmentBufferIfEmpty,
  releasePipelineSegmentBuffer,
  resolveOfflineSegmentBufferId,
} from '../../segmentbuffer';
import type {
  OfflineSegmentBufferIdSource,
  OfflineSegmentBufferInfo,
  SpeechSegmentMeta,
} from '../../segmentbuffer/types';
import {
  getOfflineTextBufferTextSlice,
  getPipelineTextBufferInfo,
  resolveOfflineTextBufferId,
} from '../../textbuffer';
import type {
  OfflineTextBufferIdSource,
  OfflineTextBufferInfo,
} from '../../textbuffer/types';
import { resolveAlignmentOnnxPath } from '../resolveAlignmentOnnxPath';
import {
  hasAlignableAlignmentLetters,
  prepareAlignmentTranscript,
  type AlignmentModelProfile,
} from '../modelProfiles';
import { throwIfOrchestrationAborted } from '../../pipeline/cancellation';
import {
  addSegmentLink,
  createSegmentLinkMap,
  releaseSegmentLinkMap,
} from '../../segment';
import type { SegmentLinkMapRef } from '../../segment/segment-link';
import type {
  AlignmentAccurateModelConfig,
  AlignmentErrorCode,
  AlignmentWarning,
  AlignmentWarningCode,
  AlignTextToAudioWriteResult,
  OrchestrationProgress,
} from '../types';
import { createAlignmentProgressSession } from '../progress';
import {
  advanceCursor,
  createChunkedForcedCtcCursor,
  getRemainingUnitCount,
  isCursorExhausted,
  peekCursorPrefix,
  peekCursorWindow,
} from './cursor';
import type {
  ChunkedForcedCtcAnchor,
  ChunkedForcedCtcCursorState,
  ChunkedForcedCtcNativeResult,
  ChunkedForcedCtcNativeToken,
} from './types';

type ChunkedForcedCtcRuntimeError = Error & { code: AlignmentErrorCode };

function createChunkedForcedCtcError(
  code: AlignmentErrorCode,
  message: string,
  cause?: unknown
): ChunkedForcedCtcRuntimeError {
  // `message` is often the native text, which already starts with the code.
  const error = sdkError(code, message) as ChunkedForcedCtcRuntimeError;
  if (cause instanceof Error) {
    (error as Error & { cause?: unknown }).cause = cause;
  }
  return error;
}

function asOfflineTextBufferInfo(
  info: unknown,
  fieldName: string
): OfflineTextBufferInfo {
  if (
    typeof info === 'object' &&
    info != null &&
    (info as { kind?: unknown }).kind === 'offlineTextBuffer'
  ) {
    return info as OfflineTextBufferInfo;
  }

  throw createChunkedForcedCtcError(
    'ALIGNMENT_OPTIONS_INVALID',
    `${fieldName} must resolve to an offline text buffer.`
  );
}

function asOfflineAudioBufferInfo(info: unknown): OfflineAudioBufferInfo {
  if (
    typeof info === 'object' &&
    info != null &&
    (info as { kind?: unknown }).kind === 'offlinePcmBuffer'
  ) {
    return info as OfflineAudioBufferInfo;
  }

  throw createChunkedForcedCtcError(
    'ALIGNMENT_OPTIONS_INVALID',
    'audioIn must resolve to an offline audio buffer.'
  );
}

function asOfflineSegmentBufferInfo(
  info: unknown,
  fieldName: string
): OfflineSegmentBufferInfo {
  if (
    typeof info === 'object' &&
    info != null &&
    (info as { kind?: unknown }).kind === 'offlineSegmentBuffer'
  ) {
    return info as OfflineSegmentBufferInfo;
  }

  throw createChunkedForcedCtcError(
    'ALIGNMENT_OPTIONS_INVALID',
    `${fieldName} must resolve to an offline segment buffer.`
  );
}

function normalizeGranularity(
  granularity?: 'sentence' | 'word'
): 'sentence' | 'word' {
  return granularity === 'word' ? 'word' : 'sentence';
}

function toSpeechAnchors(segments: unknown[]): ChunkedForcedCtcAnchor[] {
  return segments
    .filter(
      (segment): segment is SpeechSegmentMeta =>
        typeof segment === 'object' &&
        segment != null &&
        (segment as { kind?: unknown }).kind === 'speech'
    )
    .map((segment) => ({
      id: segment.id,
      startSample: segment.startSample,
      endSample: segment.endSample,
      sampleRate: segment.sampleRate,
    }))
    .sort((a, b) => a.startSample - b.startSample || a.endSample - b.endSample);
}

function assertAnchorRangeWithinAudio(
  anchor: ChunkedForcedCtcAnchor,
  audioInfo: OfflineAudioBufferInfo
): void {
  if (
    anchor.startSample < 0 ||
    anchor.endSample <= anchor.startSample ||
    anchor.endSample > audioInfo.numSamples
  ) {
    throw createChunkedForcedCtcError(
      'ALIGNMENT_ANCHOR_OUT_OF_RANGE',
      `Anchor ${anchor.id} exceeds audio bounds (${anchor.startSample}-${anchor.endSample} over 0-${audioInfo.numSamples}).`
    );
  }
}

function parseNativeTokens(rawTokens: unknown): ChunkedForcedCtcNativeToken[] {
  if (!Array.isArray(rawTokens)) {
    return [];
  }

  return rawTokens
    .map((token) => {
      if (typeof token !== 'object' || token == null) {
        return null;
      }

      const text =
        typeof (token as { text?: unknown }).text === 'string'
          ? ((token as { text: string }).text ?? '').trim()
          : '';
      const startMs = Number((token as { startMs?: unknown }).startMs);
      const endMs = Number((token as { endMs?: unknown }).endMs);
      if (!text || !Number.isFinite(startMs) || !Number.isFinite(endMs)) {
        return null;
      }

      const normalizedStart = Math.max(0, startMs);
      const normalizedEnd = Math.max(normalizedStart, endMs);
      return {
        text,
        startMs: normalizedStart,
        endMs: normalizedEnd,
      };
    })
    .filter((token): token is ChunkedForcedCtcNativeToken => token != null);
}

function parseNativeResult(raw: unknown): ChunkedForcedCtcNativeResult {
  if (typeof raw !== 'object' || raw == null) {
    return {
      tokens: [],
      consumedTokenCount: 0,
    };
  }

  const consumedTokenCountRaw = Number(
    (raw as { consumedTokenCount?: unknown }).consumedTokenCount
  );

  const diagnosticsRaw = (raw as { diagnostics?: unknown }).diagnostics;
  const diagnostics =
    typeof diagnosticsRaw === 'object' && diagnosticsRaw != null
      ? {
          ...(Number.isFinite(
            Number(
              (diagnosticsRaw as { ctcBlankRatio?: unknown }).ctcBlankRatio
            )
          )
            ? {
                ctcBlankRatio: Number(
                  (diagnosticsRaw as { ctcBlankRatio: number }).ctcBlankRatio
                ),
              }
            : {}),
          ...(Number.isFinite(
            Number(
              (diagnosticsRaw as { framesProcessed?: unknown }).framesProcessed
            )
          )
            ? {
                framesProcessed: Number(
                  (diagnosticsRaw as { framesProcessed: number })
                    .framesProcessed
                ),
              }
            : {}),
        }
      : undefined;

  return {
    tokens: parseNativeTokens((raw as { tokens?: unknown }).tokens),
    consumedTokenCount: Number.isFinite(consumedTokenCountRaw)
      ? Math.max(0, Math.trunc(consumedTokenCountRaw))
      : 0,
    ...(diagnostics != null ? { diagnostics } : {}),
  };
}

function addWarning(
  warnings: AlignmentWarning[],
  code: AlignmentWarningCode,
  message: string
): void {
  if (warnings.some((warning) => warning.code === code)) {
    return;
  }
  warnings.push({ code, message });
}

function toWarningCode(
  warnings: AlignmentWarning[]
): AlignmentWarningCode | undefined {
  return warnings[0]?.code;
}

function hasAlignableForcedCtcTokens(
  text: string,
  profile: AlignmentModelProfile,
  language?: string
): boolean {
  const prepared = prepareAlignmentTranscript(text, profile, language);
  return hasAlignableAlignmentLetters(prepared);
}

function isNoAlignableTokensNativeError(error: unknown): boolean {
  const message =
    error instanceof Error
      ? error.message
      : typeof error === 'object' &&
        error != null &&
        typeof (error as { message?: unknown }).message === 'string'
      ? (error as { message: string }).message
      : String(error ?? '');
  return /no alignable tokens/i.test(message);
}

function logChunkedForcedCtc(
  message: string,
  details?: Record<string, unknown>
): void {
  if (typeof __DEV__ !== 'undefined' && __DEV__) {
    console.log('[SherpaOnnx:alignment]', message, details ?? {});
  }
}

function skipUnalignableCursorUnits(
  cursor: ChunkedForcedCtcCursorState,
  warnings: AlignmentWarning[],
  reason: 'precheck' | 'native_empty_vocab',
  profile: AlignmentModelProfile,
  language?: string
): number {
  let skipped = 0;
  while (!isCursorExhausted(cursor)) {
    const unit = cursor.units[cursor.cursorIndex];
    if (
      unit == null ||
      hasAlignableForcedCtcTokens(unit.text, profile, language)
    ) {
      break;
    }
    const preview =
      unit.text.length > 48 ? `${unit.text.slice(0, 48)}…` : unit.text;
    advanceCursor(cursor, 1);
    skipped += 1;
    logChunkedForcedCtc('chunkedForcedCtc.skip_unalignable_unit', {
      reason,
      unitPreview: preview,
      cursorIndex: cursor.cursorIndex,
    });
  }
  if (skipped > 0) {
    addWarning(
      warnings,
      'ALIGNMENT_UNALIGNABLE_TEXT_SKIPPED',
      'Skipped reference units with no alignable CTC vocabulary tokens (e.g. tags, digits, punctuation).'
    );
  }
  return skipped;
}

function deriveLinkConfidence(
  diagnostics: ChunkedForcedCtcNativeResult['diagnostics']
): number | undefined {
  const blankRatio = diagnostics?.ctcBlankRatio;
  if (typeof blankRatio !== 'number' || !Number.isFinite(blankRatio)) {
    return undefined;
  }
  const confidence = 1 - blankRatio;
  return Math.max(0, Math.min(1, confidence));
}

function mapNativeChunkedForcedCtcError(
  error: unknown
): ChunkedForcedCtcRuntimeError {
  const errorObj =
    typeof error === 'object' && error != null
      ? (error as { code?: unknown; message?: unknown })
      : undefined;

  const codeFromObject =
    typeof errorObj?.code === 'string' ? errorObj.code.trim() : '';
  const messageFromObject =
    typeof errorObj?.message === 'string' ? errorObj.message.trim() : '';
  const messageFromError =
    error instanceof Error && typeof error.message === 'string'
      ? error.message.trim()
      : messageFromObject;

  const codeFromMessage = (() => {
    const idx = messageFromError.indexOf(':');
    if (idx <= 0) {
      return '';
    }
    return messageFromError.slice(0, idx).trim();
  })();

  const normalizedCode =
    codeFromObject.length > 0 ? codeFromObject : codeFromMessage;

  if (normalizedCode === 'ALIGNMENT_OUT_OF_MEMORY') {
    return createChunkedForcedCtcError(
      'ALIGNMENT_OUT_OF_MEMORY',
      messageFromError ||
        'ALIGNMENT_OUT_OF_MEMORY: Native alignment ran out of memory.',
      error
    );
  }

  if (
    normalizedCode === 'ALIGNMENT_MODEL_LOAD_FAILED' ||
    normalizedCode === 'ALIGNMENT_ANCHOR_OUT_OF_RANGE' ||
    normalizedCode === 'ALIGNMENT_FORCED_CTC_FAILED'
  ) {
    return createChunkedForcedCtcError(
      normalizedCode,
      messageFromError ||
        `${normalizedCode}: Native forced CTC alignment failed.`,
      error
    );
  }

  if (normalizedCode === 'ALIGNMENT_PROVIDER_FAILED') {
    // A run that failed off cpu keeps its code and userInfo.provider.
    const failed = createChunkedForcedCtcError(
      'ALIGNMENT_PROVIDER_FAILED',
      withoutCodePrefix(messageFromError, normalizedCode) ||
        'Native alignment failed under an execution provider other than cpu.',
      error
    ) as ReturnType<typeof createChunkedForcedCtcError> & {
      userInfo?: { provider: string };
    };
    failed.userInfo = providerUserInfoOf(error, messageFromError);
    return failed;
  }

  return createChunkedForcedCtcError(
    'ALIGNMENT_NATIVE_UNKNOWN',
    messageFromError ||
      'ALIGNMENT_NATIVE_UNKNOWN: Native forced CTC alignment failed with an unknown error.',
    error
  );
}

interface RunAccurateChunkedForcedCtcInput {
  textIn: OfflineTextBufferIdSource;
  audioIn: OfflineAudioBufferIdSource;
  segmentOut: OfflineSegmentBufferIdSource;
  anchorSegmentBuffer: OfflineSegmentBufferIdSource;
  model: AlignmentAccurateModelConfig;
  granularity?: 'sentence' | 'word';
  language?: string;
  onProgress?: (progress: OrchestrationProgress) => void;
  /** Checked before the run and before each anchor attempt (incl. retries). */
  signal?: AbortSignal;
}

export async function runAccurateChunkedForcedCtc(
  input: RunAccurateChunkedForcedCtcInput
): Promise<AlignTextToAudioWriteResult> {
  const signal = input.signal;
  throwIfOrchestrationAborted(signal);
  const progressSession = createAlignmentProgressSession(input.onProgress);

  const textInBufferId = resolveOfflineTextBufferId(input.textIn);
  const audioInBufferId = resolvePipelineAudioBufferId(input.audioIn);
  const segmentOutBufferId = resolveOfflineSegmentBufferId(input.segmentOut);
  const anchorSegmentBufferId = resolveOfflineSegmentBufferId(
    input.anchorSegmentBuffer
  );

  const textInfo = asOfflineTextBufferInfo(
    await getPipelineTextBufferInfo(textInBufferId),
    'textIn'
  );

  const [
    audioInfoRaw,
    anchorInfoRaw,
    segmentOutInfoRaw,
    referenceTextRaw,
    resolvedModel,
  ] = await Promise.all([
    getPipelineAudioBufferInfo(audioInBufferId),
    getPipelineSegmentBufferInfo(anchorSegmentBufferId),
    getPipelineSegmentBufferInfo(segmentOutBufferId),
    getOfflineTextBufferTextSlice(textInBufferId, 0, textInfo.utf16Length ?? 0),
    resolveAlignmentOnnxPath(input.model),
  ]);
  const resolvedModelPath = resolvedModel.modelPath;
  const resolvedVocabPath = resolvedModel.vocabPath;
  const alignmentProfile = resolvedModel.profile;
  const languageOpt =
    typeof input.language === 'string' ? input.language : undefined;
  const providerOpt =
    input.model.provider !== undefined
      ? encodeProviderRequest(input.model.provider)
      : undefined;
  const numThreadsOpt =
    typeof input.model.numThreads === 'number'
      ? input.model.numThreads
      : undefined;

  const audioInfo = asOfflineAudioBufferInfo(audioInfoRaw);
  const anchorInfo = asOfflineSegmentBufferInfo(
    anchorInfoRaw,
    'anchorSegmentBuffer'
  );
  const segmentOutInfo = asOfflineSegmentBufferInfo(
    segmentOutInfoRaw,
    'segmentOut'
  );

  if ((segmentOutInfo.segmentCount ?? 0) > 0) {
    throw createChunkedForcedCtcError(
      'ALIGNMENT_OPTIONS_INVALID',
      'segmentOut must be an empty offline segment buffer for chunkedForcedCtc output materialization.'
    );
  }

  const granularity = normalizeGranularity(input.granularity);
  const anchorsRaw = await getOfflineSegmentBufferSegments(
    anchorSegmentBufferId,
    0,
    anchorInfo.segmentCount ?? 0
  );
  const anchors = toSpeechAnchors(anchorsRaw);

  if (anchors.length === 0) {
    return {
      outputSegmentBufferId: segmentOutBufferId,
      segmentsWritten: 0,
      sessionCreated: false,
    };
  }

  const cursor = createChunkedForcedCtcCursor(referenceTextRaw, granularity);
  if (isCursorExhausted(cursor)) {
    return {
      outputSegmentBufferId: segmentOutBufferId,
      segmentsWritten: 0,
      sessionCreated: false,
    };
  }

  throwIfOrchestrationAborted(signal);
  const warnings: AlignmentWarning[] = [];
  const outputLiveSegmentBuffer = await createEmptyLiveSegmentBuffer({
    sourceAudioBufferId: audioInBufferId,
  });
  // Released again when the run fails or is cancelled (never reaches the caller).
  let createdLinkMap: SegmentLinkMapRef | undefined;

  let segmentsWritten = 0;
  // The provider the native runs reported (the last one wins).
  let executionProvider: string | undefined;
  let providerAttempts: readonly ProviderAttempt[] | undefined;
  // Any native run of the call created the session.
  let sessionCreated = false;
  let consecutiveNoProgress = 0;

  try {
    const linkMap = await createSegmentLinkMap({
      textBufferId: textInBufferId,
      audioBufferId: audioInBufferId,
    }).catch((error) => {
      throw createChunkedForcedCtcError(
        'ALIGNMENT_LINKER_FAILED',
        'chunkedForcedCtc failed to create alignment SegmentLinkMap.',
        error
      );
    });
    createdLinkMap = linkMap;

    for (const [i, anchor] of anchors.entries()) {
      assertAnchorRangeWithinAudio(anchor, audioInfo);
      if (isCursorExhausted(cursor)) {
        break;
      }

      const anchorFrameCount = anchor.endSample - anchor.startSample;
      if (anchorFrameCount <= 0) {
        continue;
      }

      const anchorDurationMs =
        anchor.sampleRate > 0
          ? (anchorFrameCount / anchor.sampleRate) * 1000
          : 0;
      const anchorDurationUs =
        anchor.sampleRate > 0
          ? Math.round((anchorFrameCount * 1_000_000) / anchor.sampleRate)
          : 0;

      // Retry the same VAD anchor after skipping tag/digit-only text windows so
      // speech audio is not dropped when non-vocab units lead the cursor.
      let anchorHandled = false;
      while (!anchorHandled && !isCursorExhausted(cursor)) {
        // Before each attempt on this anchor (first try and retries).
        throwIfOrchestrationAborted(signal);
        skipUnalignableCursorUnits(
          cursor,
          warnings,
          'precheck',
          alignmentProfile,
          languageOpt
        );
        if (isCursorExhausted(cursor)) {
          break;
        }

        const textWindow = peekCursorWindow(cursor, anchorDurationMs);
        if (textWindow.unitCount === 0 || textWindow.text.length === 0) {
          break;
        }

        if (
          !hasAlignableForcedCtcTokens(
            textWindow.text,
            alignmentProfile,
            languageOpt
          )
        ) {
          const preview =
            textWindow.text.length > 64
              ? `${textWindow.text.slice(0, 64)}…`
              : textWindow.text;
          logChunkedForcedCtc('chunkedForcedCtc.skip_unalignable_window', {
            reason: 'precheck',
            unitCount: textWindow.unitCount,
            textPreview: preview,
            anchorIndex: i,
            profile: alignmentProfile.id,
          });
          advanceCursor(cursor, textWindow.unitCount);
          addWarning(
            warnings,
            'ALIGNMENT_UNALIGNABLE_TEXT_SKIPPED',
            'Skipped reference windows with no alignable CTC vocabulary tokens (e.g. tags, digits, punctuation).'
          );
          continue;
        }

        progressSession.emitStep(i, anchors.length, anchorDurationUs, anchor);

        const preparedWindowText = prepareAlignmentTranscript(
          textWindow.text,
          alignmentProfile,
          languageOpt
        );

        let nativeResult: ChunkedForcedCtcNativeResult;
        try {
          nativeResult = parseNativeResult(
            await (async () => {
              const vocabPath =
                resolvedVocabPath.length > 0 ? resolvedVocabPath : undefined;
              const pcm = {
                audioBufferId: audioInBufferId,
                startSample: anchor.startSample,
                sampleCount: anchorFrameCount,
              };
              const raw = await SherpaOnnx.alignAccurateForcedCtcFromPcm(
                resolvedModelPath,
                preparedWindowText,
                pcm,
                audioInfo.sampleRate,
                granularity,
                languageOpt,
                vocabPath,
                providerOpt,
                numThreadsOpt
              );
              executionProvider =
                executionProviderOfNativeResult(raw) ?? executionProvider;
              providerAttempts =
                providerAttemptsOfNativeResult(raw) ?? providerAttempts;
              sessionCreated =
                sessionCreated || sessionCreatedOfNativeResult(raw);
              return raw;
            })()
          );
        } catch (error) {
          if (isNoAlignableTokensNativeError(error)) {
            const preview =
              textWindow.text.length > 64
                ? `${textWindow.text.slice(0, 64)}…`
                : textWindow.text;
            logChunkedForcedCtc('chunkedForcedCtc.skip_unalignable_window', {
              reason: 'native_empty_vocab',
              unitCount: textWindow.unitCount,
              textPreview: preview,
              anchorIndex: i,
              advanceUnits: 1,
            });
            // Advance one unit so mixed windows can recover on the next unit.
            advanceCursor(cursor, 1);
            addWarning(
              warnings,
              'ALIGNMENT_UNALIGNABLE_TEXT_SKIPPED',
              'Skipped reference units that native forced CTC rejected as having no alignable tokens.'
            );
            continue;
          }
          throw mapNativeChunkedForcedCtcError(error);
        }

        logChunkedForcedCtc('chunkedForcedCtc.native.ok', {
          anchorIndex: i,
          unitCount: textWindow.unitCount,
          consumedTokenCount: nativeResult.consumedTokenCount,
          tokenCount: nativeResult.tokens.length,
          textPreview:
            textWindow.text.length > 64
              ? `${textWindow.text.slice(0, 64)}…`
              : textWindow.text,
        });

        const maxAdvance = Math.min(
          textWindow.unitCount,
          getRemainingUnitCount(cursor)
        );
        const consumedUnitCount = Math.min(
          maxAdvance,
          Math.max(0, nativeResult.consumedTokenCount)
        );

        if (consumedUnitCount === 0) {
          consecutiveNoProgress += 1;
          addWarning(
            warnings,
            'ALIGNMENT_ANCHOR_NO_PROGRESS',
            'At least one anchor consumed zero tokens during chunkedForcedCtc forced CTC.'
          );

          if (consecutiveNoProgress >= 3) {
            throw createChunkedForcedCtcError(
              'ALIGNMENT_FORCED_CTC_STUCK',
              'chunkedForcedCtc made no cursor progress for three consecutive anchors.'
            );
          }

          anchorHandled = true;
          break;
        }

        consecutiveNoProgress = 0;

        const consumedWindow = peekCursorPrefix(cursor, consumedUnitCount);
        const advanced = advanceCursor(cursor, consumedUnitCount);
        if (advanced <= 0) {
          anchorHandled = true;
          break;
        }

        if (nativeResult.tokens.length > 0) {
          const linkConfidence = deriveLinkConfidence(nativeResult.diagnostics);
          const textSegmentId = `ref_${consumedWindow.startUnitIndex}_${consumedWindow.endUnitIndex}`;
          for (const token of nativeResult.tokens) {
            const localStartSample = Math.max(
              0,
              Math.trunc((token.startMs / 1000) * anchor.sampleRate)
            );
            const localEndSample = Math.max(
              localStartSample,
              Math.trunc((token.endMs / 1000) * anchor.sampleRate)
            );
            const startSample = Math.min(
              anchor.endSample,
              anchor.startSample + localStartSample
            );
            const endSample = Math.min(
              anchor.endSample,
              Math.max(startSample, anchor.startSample + localEndSample)
            );
            const durationUs =
              anchor.sampleRate > 0
                ? Math.round(
                    ((endSample - startSample) * 1_000_000) / anchor.sampleRate
                  )
                : 0;

            const appended = await appendLiveSegment(
              outputLiveSegmentBuffer.bufferId,
              {
                kind: 'alignment',
                sourceAudioBufferId: audioInBufferId,
                startSample,
                endSample,
                sampleRate: anchor.sampleRate,
                durationUs,
                payload: {
                  text: token.text,
                  timingMode: 'accurate',
                  granularity,
                },
              }
            );
            await addSegmentLink(linkMap, {
              textSegmentId,
              speechSegmentId: appended.segmentId,
              linkType: 'alignment',
              ...(typeof linkConfidence === 'number'
                ? { confidence: linkConfidence }
                : {}),
              meta: {
                strategy: 'chunked_forced_ctc',
                consumedWindow: {
                  startUnitIndex: consumedWindow.startUnitIndex,
                  endUnitIndex: consumedWindow.endUnitIndex,
                  unitCount: consumedWindow.unitCount,
                },
              },
            }).catch((error) => {
              throw createChunkedForcedCtcError(
                'ALIGNMENT_LINKER_FAILED',
                'chunkedForcedCtc failed to materialize alignment links.',
                error
              );
            });
            segmentsWritten += 1;
          }
        } else {
          const fallbackStart = anchor.startSample;
          const fallbackEnd = anchor.endSample;
          const fallbackDurationUs =
            anchor.sampleRate > 0
              ? Math.round(
                  ((fallbackEnd - fallbackStart) * 1_000_000) /
                    anchor.sampleRate
                )
              : 0;

          const appended = await appendLiveSegment(
            outputLiveSegmentBuffer.bufferId,
            {
              kind: 'alignment',
              sourceAudioBufferId: audioInBufferId,
              startSample: fallbackStart,
              endSample: fallbackEnd,
              sampleRate: anchor.sampleRate,
              durationUs: fallbackDurationUs,
              payload: {
                text:
                  consumedWindow.text.length > 0
                    ? consumedWindow.text
                    : '[alignment]',
                timingMode: 'accurate',
                granularity,
              },
            }
          );
          await addSegmentLink(linkMap, {
            textSegmentId: `ref_${consumedWindow.startUnitIndex}_${consumedWindow.endUnitIndex}`,
            speechSegmentId: appended.segmentId,
            linkType: 'alignment',
            meta: {
              strategy: 'chunked_forced_ctc',
              fallback: true,
              consumedWindow: {
                startUnitIndex: consumedWindow.startUnitIndex,
                endUnitIndex: consumedWindow.endUnitIndex,
                unitCount: consumedWindow.unitCount,
              },
            },
          }).catch((error) => {
            throw createChunkedForcedCtcError(
              'ALIGNMENT_LINKER_FAILED',
              'chunkedForcedCtc failed to materialize fallback alignment links.',
              error
            );
          });
          segmentsWritten += 1;
        }

        anchorHandled = true;
      }
    }

    await finalizeLiveSegmentBuffer(outputLiveSegmentBuffer.bufferId);

    await populateOfflineSegmentBufferIfEmpty(
      segmentOutBufferId,
      outputLiveSegmentBuffer.bufferId,
      'fullIfSpooled'
    );

    if (!isCursorExhausted(cursor)) {
      addWarning(
        warnings,
        'ALIGNMENT_RESIDUAL_TOKENS_REMAINING',
        'chunkedForcedCtc completed anchors with residual reference tokens remaining.'
      );
    }

    const warningCode = toWarningCode(warnings);

    return {
      outputSegmentBufferId: segmentOutBufferId,
      segmentsWritten,
      linkMap,
      ...(executionProvider ? { executionProvider } : {}),
      ...(providerAttempts ? { providerAttempts } : {}),
      sessionCreated,
      ...(warningCode ? { warningCode } : {}),
      ...(warnings.length > 0 ? { warnings } : {}),
    };
  } catch (error) {
    if (createdLinkMap != null) {
      try {
        await releaseSegmentLinkMap(createdLinkMap);
      } catch {
        // Best-effort cleanup.
      }
    }
    throw error;
  } finally {
    await releasePipelineSegmentBuffer(outputLiveSegmentBuffer.bufferId).catch(
      () => {
        // Best-effort cleanup for temporary live segment buffer.
      }
    );
  }
}
