import { nativeErrorCode } from '../nativeBridge/nativeErrors';
import {
  appendOfflineToLiveAudioBuffer,
  appendSamplesToLiveAudioBuffer,
  createEmptyOfflineAudioBuffer,
  createOfflineAudioBufferFromOffline,
  createOfflineAudioBufferFromSamples,
  finalizeLiveAudioBuffer,
  getOfflineAudioBufferSamplesSlice,
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
  transferOfflineAudioBufferFromLive,
} from '../audiobuffer';
import { createSdkSpoolLiveAudioBuffer } from '../audiobuffer/liveCreate';
import type {
  LiveAudioBufferRef,
  OfflineAudioBufferInfo,
  OfflineAudioBufferRef,
  OfflineAudioBufferIdSource,
} from '../audiobuffer/types';
import { monoInputError } from './monoInput';
import { getSegments, segmentOfflineBuffer } from '../segment';
import type { Segment, SpeechSegment, TextSegment } from '../segment/segment';
import type { SegmentationPolicy } from '../segment/engine-types';
import {
  createEmptyOfflineTextBuffer,
  createOfflineTextBufferFromText,
  getOfflineTextBufferDurationsSlice,
  getOfflineTextBufferEmotion,
  getOfflineTextBufferEvent,
  getOfflineTextBufferLang,
  getOfflineTextBufferTextSlice,
  getOfflineTextBufferTimestampsSlice,
  getOfflineTextBufferTokensSlice,
  getPipelineTextBufferInfo,
  releasePipelineTextBuffer,
} from '../textbuffer';
import type {
  OfflineTextBufferIdSource,
  OfflineTextBufferInfo,
  OfflineTextBufferRef,
} from '../textbuffer/types';
import type { SegmentLinkMapRef } from '../segment/segment-link';
import SherpaOnnx from '../NativeSherpaOnnx';
import type { PartLabelInfo, PartTokenInfo } from './segmentTokens';
import {
  isCancellationError,
  throwIfOrchestrationAborted,
} from './cancellation';
import { nextOperationId, reportProgress } from './operationProgress';
import { AudioTimelineWriter } from './audioTimeline';
import type { AudioTimelineFill } from './audioTimeline';
import { sdkError } from '../sdkError';
import { framesToUs, usToFrames } from './time';
import {
  DEFAULT_LIVE_SPEECH_SEGMENTATION_POLICY,
  DEFAULT_SHORT_TEXT_SEGMENTATION_POLICY,
} from '../segment/defaultPolicies';

export {
  OrchestrationErrorCode,
  createOrchestrationCancelledError,
  isOrchestrationCancelledError,
  throwIfOrchestrationAborted,
} from './cancellation';
export type { OrchestrationCancelledError } from './cancellation';

export type ErrorRecoveryStrategy =
  | 'abort'
  | 'skip'
  | 'retry'
  | 'partial_result';

export type RetryExhaustedFallback = 'abort' | 'skip';

export interface OrchestrationProgress {
  currentSegment: number;
  totalSegments: number;
  fraction: number;
  /**
   * Length of the current segment in the input audio, in µs. `0` for text
   * input (punctuation, text-to-speech): a text segment has no duration.
   */
  currentSegmentDurationUs: number;
  elapsedMs: number;
  /**
   * Start of the current segment in the input audio, in µs. Set by pipelines
   * with audio input; omitted for text input.
   */
  currentSegmentStartUs?: number;
  /**
   * End of the current segment in the input audio, in µs. Set by pipelines
   * with audio input; omitted for text input.
   */
  currentSegmentEndUs?: number;
}

export interface SkippedSegmentInfo {
  segmentIndex: number;
  segmentId: string;
  error: string;
  /** Native error code (e.g. `TTS_OUT_OF_MEMORY`) when the error carried one. Every offline pipeline fills it when the native rejection had one. */
  code?: string;
  retryCount: number;
}

export interface FailedSegmentInfo {
  segmentIndex: number;
  segmentId: string;
  error: string;
  /** Native error code (e.g. `TTS_OUT_OF_MEMORY`) when the error carried one. Every offline pipeline fills it when the native rejection had one. */
  code?: string;
  retryCount: number;
}

export interface OrchestrationConfig {
  segmentation?: {
    mode?: 'off' | 'manual' | 'auto';
    policy?: SegmentationPolicy;
  };
  errorRecovery?: ErrorRecoveryStrategy;
  maxRetriesPerSegment?: number;
  retryExhaustedFallback?: RetryExhaustedFallback;
  onProgress?: (progress: OrchestrationProgress) => void;
  /**
   * When true, skip {@link onProgress} reporting so the consumer can own
   * composed progress (used by offline TTS with Sherpa generateFraction).
   */
  deferProgressToConsumer?: boolean;
  /**
   * Audio pipelines: input samples before each part (after the first) given to the
   * consumer as context and cut from its output again, so parts join without seams.
   */
  overlapSamples?: number;
  /**
   * Audio→audio runs with segmentation: keep the output on the input's
   * timeline (same length as the input). Without it the segment outputs are
   * joined back to back and time no segment covers is dropped.
   * `true` = `{ fill: 'input' }`.
   */
  preserveTiming?: boolean | AudioPreserveTimingOptions;
  overlapChars?: number;
  textSkipPlaceholder?: string;
  linkMap?: SegmentLinkMapRef;
  /**
   * Stops the run. Checked before the first segment, before each segment and
   * before each retry. A segment that is already running in native code
   * finishes first (segment granularity), except where the feature hands the
   * signal to the native call: TTS then stops after the current chunk of the
   * model (for ZipVoice after the current flow-matching step, for most other
   * models after the current sentence). On abort the run releases its
   * temporary and output buffers and rejects with
   * {@link OrchestrationCancelledError} (`code: 'ORCHESTRATION_CANCELLED'`).
   * Currently, if the signal aborts while the last segment runs, the run still
   * resolves.
   */
  signal?: AbortSignal;
}

/** How {@link OrchestrationConfig.preserveTiming} fills time no segment covers. */
export interface AudioPreserveTimingOptions {
  /**
   * What fills time before the first segment, between segments, after the
   * last, and the range of a skipped segment: the untouched input
   * (`'input'`, default: e.g. room tone between sentences stays) or silence.
   */
  fill?: AudioTimelineFill;
  /**
   * Crossfade at each seam between a segment and fill, in µs (default
   * 10 000, `0` = hard cut). Overlapping segments are always crossfaded over
   * their overlap.
   */
  crossfadeUs?: number;
}

/** Where one input segment of an audio→audio run is in the output buffer. */
export interface AudioToAudioTimelineSegment {
  /** 0-based position of the segment in this run. */
  segmentIndex: number;
  /** Input range `[inputStartSample, inputEndSample)` at the input rate. */
  inputStartSample: number;
  inputEndSample: number;
  /** The same range in µs. */
  inputStartUs: number;
  inputEndUs: number;
  /**
   * First frame of the segment's output (output rate = input rate). With
   * `preserveTiming` it equals `inputStartSample`.
   */
  outputStartSample: number;
  numSamples: number;
  /**
   * The segment failed and was skipped: its range holds silence, or the fill
   * with `preserveTiming`.
   */
  skipped: boolean;
}

/** One finished segment of {@link runOfflineAudioToTextPipeline}. */
export interface AudioToTextSegmentResult {
  /** 0-based position of the segment in this run. */
  segmentIndex: number;
  segmentCount: number;
  /** Segment range in the input audio, in µs. */
  startUs: number;
  endUs: number;
  durationUs: number;
  /** Recognized text of this segment. */
  text: string;
  /** Speech segment of the input audio. */
  speechSegmentId: string;
  /** Text segment id used in `segmentMappings`. */
  textSegmentId: string;
  /** Tokens the consumer wrote for this segment (omitted when it wrote none). */
  tokens?: string[];
  /**
   * Start time of each token in µs from the start of the whole input audio
   * (the consumer's part-relative times plus the segment start). Only set when
   * there is one per token.
   */
  timestampsUs?: number[];
  /** Duration of each token in µs. Only set when there is one per token. */
  durationsUs?: number[];
  /** Language the consumer wrote for this segment (omitted when it wrote none). */
  lang?: string;
  /** Emotion the consumer wrote for this segment (omitted when it wrote none). */
  emotion?: string;
  /** Audio event the consumer wrote for this segment (omitted when it wrote none). */
  event?: string;
}

/** Config of {@link runOfflineAudioToTextPipeline}. */
export interface AudioToTextOrchestrationConfig extends OrchestrationConfig {
  /**
   * Called after each completed segment (not for skipped or failed ones).
   * Errors thrown by the callback are ignored.
   */
  onSegment?: (segment: AudioToTextSegmentResult) => void;
}

/** Per-segment context passed to {@link runOfflineTextToAudioPipeline} consumers. */
export type TextToAudioSegmentContext = {
  segmentIndex: number;
  segmentCount: number;
  elapsedMs: number;
};

export interface OrchestrationResult<TOutput> {
  outputBuffer?: TOutput;
  status: 'complete' | 'partial' | 'failed';
  totalSegments: number;
  completedSegments: number;
  skippedSegments: SkippedSegmentInfo[];
  failedSegment?: FailedSegmentInfo;
  processingTimeMs: number;
  linkMap?: SegmentLinkMapRef;
}

export interface AudioToTextSegmentMapping {
  speechSegmentId: string;
  textSegmentId: string;
  segmentIndex: number;
  text: string;
  /** Same as {@link AudioToTextSegmentResult.tokens}. */
  tokens?: string[];
  /** Same as {@link AudioToTextSegmentResult.timestampsUs} (whole-input µs). */
  timestampsUs?: number[];
  /** Same as {@link AudioToTextSegmentResult.durationsUs}. */
  durationsUs?: number[];
  /** Same as {@link AudioToTextSegmentResult.lang}. */
  lang?: string;
  /** Same as {@link AudioToTextSegmentResult.emotion}. */
  emotion?: string;
  /** Same as {@link AudioToTextSegmentResult.event}. */
  event?: string;
  /** Audio time this segment covers, in µs. */
  durationUs?: number;
}

export interface TextToAudioSegmentMapping {
  textSegmentId: string;
  speechSegmentId: string;
  segmentIndex: number;
  text: string;
}

/** Result of an audio→audio run: also where every segment is in the output. */
export interface AudioToAudioOrchestrationResult<TOutput>
  extends OrchestrationResult<TOutput> {
  /**
   * Segments that are in the output, in output order: completed and skipped
   * ones, plus with `preserveTiming` the one that ended a `partial_result`
   * run (its range holds the fill).
   */
  timeline: AudioToAudioTimelineSegment[];
}

export interface AudioToTextOrchestrationResult
  extends OrchestrationResult<OfflineTextBufferRef> {
  segmentMappings: AudioToTextSegmentMapping[];
}

/** Where one text segment landed in the synthesized audio. */
export interface TextToAudioTimelineSegment {
  segmentIndex: number;
  /** UTF-16 range of the segment in the input text buffer. */
  utf16Start: number;
  utf16End: number;
  /** First sample of the segment's audio in the output buffer. */
  startSample: number;
  numSamples: number;
  /** The segment failed and was replaced by a short silence. */
  skipped: boolean;
}

export interface TextToAudioOrchestrationResult
  extends OrchestrationResult<OfflineAudioBufferRef> {
  segmentMappings: TextToAudioSegmentMapping[];
  /** Per-segment text and sample ranges (completed and skipped segments). */
  timeline: TextToAudioTimelineSegment[];
}

type SessionState =
  | 'created'
  | 'running'
  | 'recovering'
  | 'completing'
  | 'done'
  | 'failed';

function nextSessionId(prefix: string): string {
  return nextOperationId(prefix);
}

class OrchestrationSession {
  private _state: SessionState = 'created';
  private readonly _startedAtMs = Date.now();
  private _completedSegments = 0;
  private readonly _skippedSegments: SkippedSegmentInfo[] = [];
  private _failedSegment: FailedSegmentInfo | undefined;

  constructor(readonly sessionId: string) {}

  get state(): SessionState {
    return this._state;
  }

  get startedAtMs(): number {
    return this._startedAtMs;
  }

  get completedSegments(): number {
    return this._completedSegments;
  }

  get skippedSegments(): SkippedSegmentInfo[] {
    return this._skippedSegments;
  }

  get failedSegment(): FailedSegmentInfo | undefined {
    return this._failedSegment;
  }

  start(): void {
    this.assertState('created');
    this._state = 'running';
  }

  markRecovering(): void {
    if (this._state === 'running' || this._state === 'recovering') {
      this._state = 'recovering';
    }
  }

  markCompleting(): void {
    if (this._state === 'running' || this._state === 'recovering') {
      this._state = 'completing';
    }
  }

  markDone(): void {
    this._state = 'done';
  }

  fail(failed: FailedSegmentInfo): void {
    this._failedSegment = failed;
    this._state = 'failed';
  }

  addCompletedSegment(): void {
    this._completedSegments += 1;
  }

  addSkippedSegment(skipped: SkippedSegmentInfo): void {
    this._skippedSegments.push(skipped);
  }

  setFailedSegment(failed: FailedSegmentInfo): void {
    this._failedSegment = failed;
  }

  isTerminal(): boolean {
    return this._state === 'done' || this._state === 'failed';
  }

  private assertState(expected: SessionState): void {
    if (this._state !== expected) {
      throw sdkError(
        'ORCHESTRATION_INVALID_STATE',
        `expected ${expected}, got ${this._state}`
      );
    }
  }
}

function normalizeRecovery(
  strategy: ErrorRecoveryStrategy | undefined
): ErrorRecoveryStrategy {
  return strategy ?? 'abort';
}

function normalizeRetryCount(value: number | undefined): number {
  if (value == null || !Number.isFinite(value)) return 2;
  return Math.max(0, Math.trunc(value));
}

function normalizeRetryFallback(
  value: RetryExhaustedFallback | undefined
): RetryExhaustedFallback {
  return value === 'skip' ? 'skip' : 'abort';
}

function formatError(err: unknown): string {
  if (err instanceof Error && typeof err.message === 'string') {
    return err.message;
  }
  return String(err);
}

/** `{ code }` when `err` carries a string code (native promise rejections do). */
function errorCodeField(err: unknown): { code?: string } {
  const code = nativeErrorCode(err);
  return code !== undefined ? { code } : {};
}

function hasSynthesizableText(text: string): boolean {
  return text.trim().length > 0;
}

/**
 * Prefer materialized segment text from `segmentOfflineBuffer()` — it matches
 * native chunking. Re-slicing via `getOfflineTextBufferTextSlice` with
 * `startOffset`/`endOffset` breaks on iOS when those offsets were UTF-8 bytes.
 */
async function resolveOfflineTextSegmentInput(
  input: OfflineTextBufferIdSource,
  seg: TextSegment,
  options: {
    overlapChars: number;
    segmentIndex: number;
    previousSegment?: TextSegment;
  }
): Promise<{ text: string; overlapLength: number }> {
  const materialized =
    typeof seg.text === 'string' && seg.text.length > 0 ? seg.text : null;

  if (options.overlapChars > 0 && options.segmentIndex > 0) {
    const prevText = options.previousSegment?.text ?? '';
    // A UTF-16 limit can fall between the halves of a supplementary character.
    const start = Math.max(0, prevText.length - options.overlapChars);
    const tail = prevText.slice(
      /[\uDC00-\uDFFF]/.test(prevText[start] ?? '') ? start + 1 : start
    );
    if (materialized != null) {
      return { text: tail + materialized, overlapLength: tail.length };
    }
  } else if (materialized != null) {
    return { text: materialized, overlapLength: 0 };
  }

  const overlapStart =
    options.overlapChars > 0 && options.segmentIndex > 0
      ? Math.max(0, seg.startOffset - options.overlapChars)
      : seg.startOffset;
  const span = Math.max(0, seg.endOffset - overlapStart);
  if (span <= 0) {
    return { text: '', overlapLength: 0 };
  }
  const text = await getOfflineTextBufferTextSlice(input, overlapStart, span);
  return { text, overlapLength: Math.max(0, seg.startOffset - overlapStart) };
}

const whitespace = /^\s$/u;
const punctuation = /^\p{P}$/u;

function stripTextOverlap(
  output: string,
  input: string,
  length: number,
  previousOutput?: string
): string {
  if (length === 0) return output;

  // Punctuation can add marks and change spacing or casing. Only cut an
  // output prefix if its contents match the context we actually supplied.
  const context = input.slice(0, length).trimEnd();
  const previous = previousOutput ?? '';
  const unmatched = () => {
    // A consumer may rewrite the context the same way on both passes.
    // Only remove a repeated result if the entire new text is accounted for.
    const left = previous.trimEnd();
    if (left && output.startsWith(left)) {
      const rest = output.slice(left.length);
      const content = (text: string) =>
        text.replace(/[\s\p{P}]/gu, '').toLowerCase();
      const current = content(input.slice(length));
      if (current && content(rest) === current) {
        return /\s$/u.test(previous) ? rest.trimStart() : rest;
      }
    }
    // Otherwise a consumer can rewrite or omit context. Never guess how much to cut.
    console.warn(
      'Could not match text overlap, preserving the consumer output'
    );
    const hadSpace =
      /\s$/u.test(input.slice(0, length)) || /^\s/u.test(input.slice(length));
    return hadSpace &&
      previous &&
      !/\s$/u.test(previous) &&
      /^[^\s\p{P}]/u.test(output)
      ? ' ' + output
      : output;
  };
  const expected = context[Symbol.iterator]();
  let next = expected.next();
  let end = 0;
  for (const char of output) {
    if (next.done) break;
    while (
      !next.done &&
      whitespace.test(next.value) &&
      !whitespace.test(char) &&
      (!punctuation.test(char) || char === input[length])
    ) {
      next = expected.next();
    }
    if (next.done) break;
    if (
      char.toLowerCase() === next.value.toLowerCase() ||
      (whitespace.test(char) && whitespace.test(next.value))
    ) {
      next = expected.next();
    } else if (!punctuation.test(char) && !whitespace.test(char)) {
      return unmatched();
    }
    end += char.length;
  }
  if (!next.done) return unmatched();

  // The second pass can see the words on both sides of the boundary. Keep
  // its inserted marks unless the previous output already supplied a mark.
  const inserted = /^\p{P}+/u.exec(output.slice(end))?.[0] ?? '';
  if (
    inserted &&
    !/^\p{P}/u.test(input.slice(length)) &&
    /\p{P}\s*$/u.test(previous)
  ) {
    end += inserted.length;
  }
  const rest = output.slice(end);
  return /\s$/u.test(previous) ? rest.trimStart() : rest;
}

type SegmentTimeRange = { startUs: number; endUs: number };

function reportSegmentProgress(
  session: OrchestrationSession,
  config: OrchestrationConfig,
  currentSegment: number,
  totalSegments: number,
  currentSegmentDurationUs: number,
  range?: SegmentTimeRange
): void {
  if (!config.onProgress || config.deferProgressToConsumer) return;
  const fraction = totalSegments > 0 ? currentSegment / totalSegments : 1;
  reportProgress(config.onProgress, {
    currentSegment,
    totalSegments,
    fraction,
    currentSegmentDurationUs,
    elapsedMs: Date.now() - session.startedAtMs,
    ...(range
      ? {
          currentSegmentStartUs: range.startUs,
          currentSegmentEndUs: range.endUs,
        }
      : {}),
  });
}

/** Position of a speech segment in the input audio, in µs. */
function speechSegmentTimeRange(
  seg: SpeechSegment,
  inputSampleRate: number
): SegmentTimeRange {
  const sampleRate =
    inputSampleRate > 0 ? inputSampleRate : seg.sampleRate ?? 0;
  if (sampleRate <= 0) {
    return { startUs: 0, endUs: seg.durationUs ?? 0 };
  }
  return {
    startUs: framesToUs(seg.startOffset, sampleRate),
    endUs: framesToUs(seg.endOffset, sampleRate),
  };
}

function joinPath(base: string, name: string): string {
  const trimmed = base.endsWith('/') ? base.slice(0, -1) : base;
  return `${trimmed}/${name}`;
}

async function resolveOrchestrationAccumulatorPath(
  sessionId: string,
  outputIndex?: number
): Promise<string> {
  const tmpDir = await SherpaOnnx.resolveAppBaseDir('tmp');
  const suffix = outputIndex != null ? `_out${outputIndex}` : '';
  return joinPath(tmpDir, `orch_${sessionId}_acc${suffix}.wav`);
}

function asSpeechSegment(seg: Segment): SpeechSegment {
  if (seg.domain !== 'speech') {
    throw sdkError(
      'ORCHESTRATION_INVALID_SEGMENT',
      `expected speech segment, received ${seg.domain}`
    );
  }
  return seg;
}

function asTextSegment(seg: Segment): TextSegment {
  if (seg.domain !== 'text') {
    throw sdkError(
      'ORCHESTRATION_INVALID_SEGMENT',
      `expected text segment, received ${seg.domain}`
    );
  }
  return seg;
}

async function finalizeAudioAccumulator(
  accumulator: LiveAudioBufferRef,
  sampleRate: number,
  totalSamplesAppended: number
): Promise<OfflineAudioBufferRef> {
  const liveId = accumulator.bufferId;
  await finalizeLiveAudioBuffer(liveId);

  if (totalSamplesAppended <= 0) {
    await releasePipelineAudioBuffer(liveId);
    return createEmptyOfflineAudioBuffer(sampleRate, 1);
  }

  try {
    return await transferOfflineAudioBufferFromLive(liveId, 'fullIfSpooled');
  } catch {
    // Transfer failed after finalize: ensure live accumulator is released.
    await releasePipelineAudioBuffer(liveId);
    throw sdkError(
      'ORCHESTRATION_TRANSFER_FAILED',
      'failed to transfer finalized accumulator to offline buffer'
    );
  }
}

async function collectSpeechSegments(
  input: OfflineAudioBufferIdSource,
  info: OfflineAudioBufferInfo,
  config: OrchestrationConfig,
  sessionId: string
): Promise<SpeechSegment[]> {
  const mode = config.segmentation?.mode ?? 'off';
  if (mode === 'off') {
    // Mono (checked at the entry): frames and samples are the same numbers.
    if (info.numSamples <= 0) return [];
    return [
      {
        segmentId: `speech_full_${sessionId}`,
        domain: 'speech',
        startOffset: 0,
        endOffset: info.numSamples,
        reason: 'finalize',
        source: 'external',
        createdAtMs: Date.now(),
        segmentIndex: 0,
        sourceAudioBufferId: info.bufferId,
        sampleRate: info.sampleRate,
        durationUs: framesToUs(info.numSamples, info.sampleRate),
      },
    ];
  }

  await segmentOfflineBuffer(
    input,
    config.segmentation?.policy ?? DEFAULT_LIVE_SPEECH_SEGMENTATION_POLICY
  );

  const segments = await getSegments(input);
  return segments.map(asSpeechSegment);
}

async function collectTextSegments(
  input: OfflineTextBufferIdSource,
  info: OfflineTextBufferInfo,
  config: OrchestrationConfig,
  sessionId: string
): Promise<TextSegment[]> {
  const mode = config.segmentation?.mode ?? 'off';
  if (mode === 'off') {
    if (info.utf16Length <= 0) return [];
    const text = await getOfflineTextBufferTextSlice(
      input,
      0,
      info.utf16Length
    );
    return [
      {
        segmentId: `text_full_${sessionId}`,
        domain: 'text',
        startOffset: 0,
        endOffset: info.utf16Length,
        reason: 'finalize',
        source: 'external',
        createdAtMs: Date.now(),
        segmentIndex: 0,
        text,
        utf16Length: info.utf16Length,
      },
    ];
  }

  await segmentOfflineBuffer(
    input,
    config.segmentation?.policy ?? DEFAULT_SHORT_TEXT_SEGMENTATION_POLICY
  );

  const segments = await getSegments(input);
  return segments.map(asTextSegment);
}

async function cleanupAudioTemporaries(
  tempIn?: OfflineAudioBufferRef,
  tempOut?: OfflineAudioBufferRef
): Promise<void> {
  await cleanupAudioTemporariesMulti(
    tempIn,
    tempOut != null ? [tempOut] : undefined
  );
}

async function cleanupAudioTemporariesMulti(
  tempIn?: OfflineAudioBufferRef,
  tempOuts?: readonly OfflineAudioBufferRef[]
): Promise<void> {
  if (tempIn) {
    await releasePipelineAudioBuffer(tempIn.bufferId);
  }
  if (tempOuts) {
    for (const tempOut of tempOuts) {
      await releasePipelineAudioBuffer(tempOut.bufferId);
    }
  }
}

async function finalizeAudioAccumulators(
  accumulators: readonly LiveAudioBufferRef[],
  sampleRate: number,
  totalSamplesAppended: readonly number[]
): Promise<OfflineAudioBufferRef[]> {
  const outputBuffers: OfflineAudioBufferRef[] = [];
  try {
    for (let i = 0; i < accumulators.length; i++) {
      const accumulator = accumulators[i]!;
      outputBuffers.push(
        await finalizeAudioAccumulator(
          accumulator,
          sampleRate,
          totalSamplesAppended[i] ?? 0
        )
      );
    }
  } catch (error) {
    // A later output failed: the ones already moved have no owner, release them.
    for (const done of outputBuffers) {
      await releasePipelineAudioBuffer(done.bufferId).catch(() => {});
    }
    throw error;
  }
  return outputBuffers;
}

async function releaseLiveAudioAccumulators(
  accumulators: readonly LiveAudioBufferRef[]
): Promise<void> {
  for (const accumulator of accumulators) {
    try {
      await releasePipelineAudioBuffer(accumulator.bufferId);
    } catch {
      // Ignore cleanup errors in terminal path.
    }
  }
}

/**
 * Appends one part's output so that it covers exactly the part's input time: the
 * leading context (`contextFrames`) is cut, and an output a few samples shorter or
 * longer than the input (model framing) is padded with silence or trimmed. Without
 * this the result drifts against the input by a little at every part.
 *
 * Frames are counted at the accumulator's rate (the input rate); the output may use
 * another rate. Returns the frames appended (always `expectedFrames`).
 */
async function appendAudioSegmentOutputToAccumulator(args: {
  contextFrames: number;
  expectedFrames: number;
  inputInfo: OfflineAudioBufferInfo;
  tempOut: OfflineAudioBufferRef;
  accumulator: LiveAudioBufferRef;
}): Promise<number> {
  const outInfo = await getPipelineAudioBufferInfo(args.tempOut.bufferId);
  if (outInfo.kind !== 'offlinePcmBuffer') {
    throw sdkError(
      'ORCHESTRATION_CONSUMER_FAILED',
      'offline audio consumer must write to an offline audio output buffer'
    );
  }

  const accRate = args.inputInfo.sampleRate;
  const outRate = outInfo.sampleRate > 0 ? outInfo.sampleRate : accRate;
  const toOut = (frames: number) => Math.round((frames * outRate) / accRate);
  const toAcc = (samples: number) => Math.round((samples * accRate) / outRate);

  const head = Math.min(toOut(args.contextFrames), outInfo.numSamples);
  const keep = Math.min(outInfo.numSamples - head, toOut(args.expectedFrames));
  if (keep > 0) {
    if (head === 0 && keep === outInfo.numSamples) {
      await appendOfflineToLiveAudioBuffer(
        args.accumulator.bufferId,
        args.tempOut.bufferId
      );
    } else {
      appendSamplesToLiveAudioBuffer(
        args.accumulator.bufferId,
        getOfflineAudioBufferSamplesSlice(args.tempOut.bufferId, head, keep),
        outRate
      );
    }
  }
  const missing = args.expectedFrames - toAcc(Math.max(0, keep));
  if (missing > 0) {
    appendSamplesToLiveAudioBuffer(
      args.accumulator.bufferId,
      new Float32Array(missing),
      accRate
    );
  }
  return args.expectedFrames;
}

function appendSilenceToAccumulators(
  accumulators: readonly LiveAudioBufferRef[],
  silenceSamples: number,
  sampleRate: number,
  totalSamplesAppended: number[]
): void {
  if (silenceSamples <= 0) {
    return;
  }
  const silence = new Float32Array(silenceSamples);
  for (let i = 0; i < accumulators.length; i++) {
    const accumulator = accumulators[i]!;
    appendSamplesToLiveAudioBuffer(accumulator.bufferId, silence, sampleRate);
    totalSamplesAppended[i]! += silenceSamples;
  }
}

type PreserveTiming = { fill: AudioTimelineFill; crossfadeFrames: number };

function normalizePreserveTiming(
  value: OrchestrationConfig['preserveTiming'],
  sampleRate: number
): PreserveTiming | null {
  if (!value) return null;
  const options = value === true ? {} : value;
  const fill = options.fill ?? 'input';
  if (fill !== 'input' && fill !== 'silence') {
    throw sdkError(
      'ORCHESTRATION_INVALID_ARGUMENT',
      "preserveTiming.fill must be 'input' or 'silence'"
    );
  }
  const crossfadeUs = options.crossfadeUs ?? 10_000;
  if (!Number.isFinite(crossfadeUs) || crossfadeUs < 0) {
    throw sdkError(
      'ORCHESTRATION_INVALID_ARGUMENT',
      'preserveTiming.crossfadeUs must be a finite number >= 0'
    );
  }
  return {
    fill,
    crossfadeFrames: usToFrames(crossfadeUs, sampleRate),
  };
}

/** Segments in input order, clamped to the input; empty ones dropped. */
function orderSegmentsForTimeline(
  segments: SpeechSegment[],
  numSamples: number
): SpeechSegment[] {
  return segments
    .map((seg) => ({
      ...seg,
      startOffset: Math.max(0, Math.min(seg.startOffset, numSamples)),
      endOffset: Math.max(0, Math.min(seg.endOffset, numSamples)),
    }))
    .filter((seg) => seg.endOffset > seg.startOffset)
    .sort((a, b) => a.startOffset - b.startOffset);
}

/** For each segment: how much of its end the next segment overlaps. */
function overlapWithNext(segments: readonly SpeechSegment[]): number[] {
  return segments.map((seg, i) => {
    const next = segments[i + 1];
    return next ? Math.max(0, seg.endOffset - next.startOffset) : 0;
  });
}

function timelineEntry(
  index: number,
  seg: SpeechSegment,
  sampleRate: number,
  outputStartSample: number,
  skipped: boolean
): AudioToAudioTimelineSegment {
  const numSamples = Math.max(0, seg.endOffset - seg.startOffset);
  return {
    segmentIndex: index,
    inputStartSample: seg.startOffset,
    inputEndSample: seg.endOffset,
    inputStartUs: framesToUs(seg.startOffset, sampleRate),
    inputEndUs: framesToUs(seg.endOffset, sampleRate),
    outputStartSample,
    numSamples,
    skipped,
  };
}

/**
 * One part's output as samples at the input rate, exactly `expectedFrames`
 * long: the leading context cut, padded with silence or trimmed.
 */
async function readSegmentOutputAtInputRate(args: {
  tempOut: OfflineAudioBufferRef;
  contextFrames: number;
  expectedFrames: number;
  inputRate: number;
}): Promise<Float32Array> {
  const outInfo = await getPipelineAudioBufferInfo(args.tempOut.bufferId);
  if (outInfo.kind !== 'offlinePcmBuffer') {
    throw sdkError(
      'ORCHESTRATION_CONSUMER_FAILED',
      'offline audio consumer must write to an offline audio output buffer'
    );
  }
  let source: OfflineAudioBufferRef = args.tempOut;
  let numSamples = outInfo.numSamples;
  let converted: OfflineAudioBufferRef | null = null;
  if (outInfo.sampleRate > 0 && outInfo.sampleRate !== args.inputRate) {
    converted = await createOfflineAudioBufferFromOffline(args.tempOut, {
      targetSampleRateHz: args.inputRate,
    });
    source = converted;
    numSamples = converted.info.numSamples;
  }
  try {
    const out = new Float32Array(args.expectedFrames);
    const head = Math.min(args.contextFrames, numSamples);
    const keep = Math.min(numSamples - head, args.expectedFrames);
    if (keep > 0) {
      out.set(getOfflineAudioBufferSamplesSlice(source.bufferId, head, keep));
    }
    return out;
  } finally {
    if (converted) {
      await releasePipelineAudioBuffer(converted.bufferId).catch(() => {});
    }
  }
}

type OfflineAudioSegmentConsumer = (
  segIn: OfflineAudioBufferRef,
  segOuts: readonly OfflineAudioBufferRef[]
) => Promise<void>;

async function runOfflineAudioSegmentLoop(
  input: OfflineAudioBufferIdSource,
  outputCount: number,
  consumer: OfflineAudioSegmentConsumer,
  config: OrchestrationConfig,
  callerLabel: string
): Promise<AudioToAudioOrchestrationResult<readonly OfflineAudioBufferRef[]>> {
  const strategy = normalizeRecovery(config.errorRecovery);
  const maxRetries = normalizeRetryCount(config.maxRetriesPerSegment);
  const retryFallback = normalizeRetryFallback(config.retryExhaustedFallback);
  const overlapSamples = Math.max(0, Math.trunc(config.overlapSamples ?? 0));

  const session = new OrchestrationSession(nextSessionId('audio'));

  let accumulators: LiveAudioBufferRef[] = [];
  const totalSamplesAppended: number[] = [];
  const timeline: AudioToAudioTimelineSegment[] = [];

  if (outputCount <= 0) {
    return {
      status: 'failed',
      totalSegments: 0,
      completedSegments: 0,
      skippedSegments: [],
      timeline,
      failedSegment: {
        segmentIndex: -1,
        segmentId: 'audio_output_count_invalid',
        error: `ORCHESTRATION_INVALID_ARGUMENT: ${callerLabel} requires outputCount >= 1`,
        retryCount: 0,
      },
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
    };
  }

  try {
    throwIfOrchestrationAborted(config.signal);
    const inputInfo = await getPipelineAudioBufferInfo(input);
    if (inputInfo.kind !== 'offlinePcmBuffer') {
      return {
        status: 'failed',
        totalSegments: 0,
        completedSegments: 0,
        skippedSegments: [],
        timeline,
        failedSegment: {
          segmentIndex: -1,
          segmentId: 'audio_input_kind_mismatch',
          error: `ORCHESTRATION_INVALID_ARGUMENT: ${callerLabel} expects an offline audio buffer`,
          retryCount: 0,
        },
        processingTimeMs: Date.now() - session.startedAtMs,
        linkMap: config.linkMap,
      };
    }

    const monoError = monoInputError(inputInfo, callerLabel);
    if (monoError) {
      return {
        status: 'failed',
        totalSegments: 0,
        completedSegments: 0,
        skippedSegments: [],
        timeline,
        failedSegment: {
          segmentIndex: -1,
          segmentId: 'audio_input_not_mono',
          error: monoError,
          retryCount: 0,
        },
        processingTimeMs: Date.now() - session.startedAtMs,
        linkMap: config.linkMap,
      };
    }

    const preserve = normalizePreserveTiming(
      config.preserveTiming,
      inputInfo.sampleRate
    );
    const collected = await collectSpeechSegments(
      input,
      inputInfo,
      config,
      session.sessionId
    );
    // On the input's timeline segments are written in input order.
    const segments = preserve
      ? orderSegmentsForTimeline(collected, inputInfo.numSamples)
      : collected;
    const holds = preserve ? overlapWithNext(segments) : [];
    const totalSegments = segments.length;
    throwIfOrchestrationAborted(config.signal);

    accumulators = [];
    totalSamplesAppended.length = 0;
    for (let o = 0; o < outputCount; o++) {
      const accumulatorSpoolPath = await resolveOrchestrationAccumulatorPath(
        session.sessionId,
        outputCount > 1 ? o : undefined
      );
      accumulators.push(
        await createSdkSpoolLiveAudioBuffer({
          sampleRate: inputInfo.sampleRate,
          channelCount: 1,
          retention: {
            mode: 'path',
            path: accumulatorSpoolPath,
            trim: 'session',
          },
          segmentation: { mode: 'off' },
        })
      );
      totalSamplesAppended.push(0);
    }
    const writers = preserve
      ? accumulators.map(
          (acc) =>
            new AudioTimelineWriter({
              totalFrames: inputInfo.numSamples,
              fill: preserve.fill,
              crossfadeFrames: preserve.crossfadeFrames,
              readInput: (start, count) =>
                getOfflineAudioBufferSamplesSlice(input, start, count),
              append: (samples) =>
                appendSamplesToLiveAudioBuffer(
                  acc.bufferId,
                  samples,
                  inputInfo.sampleRate
                ),
            })
        )
      : null;
    // Back-to-back output position (without preserveTiming).
    let outCursor = 0;

    session.start();

    for (const [i, seg] of segments.entries()) {
      throwIfOrchestrationAborted(config.signal);
      const segRange = speechSegmentTimeRange(seg, inputInfo.sampleRate);
      reportSegmentProgress(
        session,
        config,
        i,
        totalSegments,
        seg.durationUs ?? 0,
        segRange
      );

      let attempts = 0;
      let completed = false;
      while (!completed) {
        let tempIn: OfflineAudioBufferRef | undefined;
        let tempOuts: OfflineAudioBufferRef[] | undefined;
        try {
          const segLength = Math.max(0, seg.endOffset - seg.startOffset);
          // The overlap is context before the part: given to the consumer, cut again.
          const contextFrames =
            i > 0 && segLength > 0
              ? Math.min(overlapSamples, Math.max(0, seg.startOffset))
              : 0;
          const segSamples =
            segLength > 0
              ? getOfflineAudioBufferSamplesSlice(
                  input,
                  seg.startOffset - contextFrames,
                  segLength + contextFrames
                )
              : new Float32Array(0);

          tempIn = createOfflineAudioBufferFromSamples(
            segSamples,
            inputInfo.sampleRate,
            inputInfo.channelCount,
            { targetSampleRateHz: 0 }
          );
          tempOuts = [];
          for (let o = 0; o < outputCount; o++) {
            tempOuts.push(
              await createEmptyOfflineAudioBuffer(inputInfo.sampleRate, 1)
            );
          }

          await consumer(tempIn, tempOuts);

          if (writers) {
            for (let o = 0; o < outputCount; o++) {
              const samples = await readSegmentOutputAtInputRate({
                tempOut: tempOuts[o]!,
                contextFrames,
                expectedFrames: segLength,
                inputRate: inputInfo.sampleRate,
              });
              writers[o]!.addSegment(seg.startOffset, samples, holds[i]);
            }
          } else {
            for (let o = 0; o < outputCount; o++) {
              totalSamplesAppended[o]! +=
                await appendAudioSegmentOutputToAccumulator({
                  contextFrames,
                  expectedFrames: segLength,
                  inputInfo,
                  tempOut: tempOuts[o]!,
                  accumulator: accumulators[o]!,
                });
            }
          }
          timeline.push(
            timelineEntry(
              i,
              seg,
              inputInfo.sampleRate,
              writers ? seg.startOffset : outCursor,
              false
            )
          );
          outCursor += segLength;

          session.addCompletedSegment();
          completed = true;
        } catch (err) {
          if (isCancellationError(err)) throw err;
          const error = formatError(err);
          const code = errorCodeField(err);
          session.markRecovering();

          if (strategy === 'retry' && attempts < maxRetries) {
            throwIfOrchestrationAborted(config.signal);
            attempts += 1;
            reportSegmentProgress(
              session,
              config,
              i,
              totalSegments,
              seg.durationUs ?? 0,
              segRange
            );
            continue;
          }

          const exhaustedFallback =
            strategy === 'retry' ? retryFallback : strategy;

          if (exhaustedFallback === 'skip') {
            const silenceSamples = Math.max(0, seg.endOffset - seg.startOffset);
            if (!writers) {
              // With preserveTiming the writers fill the skipped range.
              appendSilenceToAccumulators(
                accumulators,
                silenceSamples,
                inputInfo.sampleRate,
                totalSamplesAppended
              );
            }
            timeline.push(
              timelineEntry(
                i,
                seg,
                inputInfo.sampleRate,
                writers ? seg.startOffset : outCursor,
                true
              )
            );
            outCursor += silenceSamples;
            session.addSkippedSegment({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            completed = true;
          } else if (exhaustedFallback === 'partial_result') {
            session.setFailedSegment({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            if (writers) {
              // The run stops here; with preserveTiming this range and the
              // rest of the input hold the fill.
              timeline.push(
                timelineEntry(
                  i,
                  seg,
                  inputInfo.sampleRate,
                  seg.startOffset,
                  true
                )
              );
            }
            session.markCompleting();
            completed = true;
          } else {
            session.fail({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            completed = true;
          }
        } finally {
          await cleanupAudioTemporariesMulti(tempIn, tempOuts);
        }
      }

      if (session.state === 'failed') {
        break;
      }
      if (session.state === 'completing') {
        break;
      }
    }

    if (accumulators.length === 0) {
      throw sdkError('ORCHESTRATION_INTERNAL_ERROR', 'accumulators missing');
    }

    if (session.state === 'failed') {
      await releaseLiveAudioAccumulators(accumulators);
      return {
        status: 'failed',
        totalSegments: segments.length,
        completedSegments: session.completedSegments,
        skippedSegments: session.skippedSegments,
        timeline,
        ...(session.failedSegment
          ? { failedSegment: session.failedSegment }
          : {}),
        processingTimeMs: Date.now() - session.startedAtMs,
        linkMap: config.linkMap,
      };
    }

    if (writers) {
      for (let o = 0; o < writers.length; o++) {
        writers[o]!.finish();
        totalSamplesAppended[o] = writers[o]!.framesWritten;
      }
    }

    session.markCompleting();
    const outputBuffer = await finalizeAudioAccumulators(
      accumulators,
      inputInfo.sampleRate,
      totalSamplesAppended
    );

    const status: 'complete' | 'partial' =
      session.failedSegment != null ? 'partial' : 'complete';

    session.markDone();
    return {
      outputBuffer,
      status,
      totalSegments: segments.length,
      completedSegments: session.completedSegments,
      skippedSegments: session.skippedSegments,
      timeline,
      ...(session.failedSegment
        ? { failedSegment: session.failedSegment }
        : {}),
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
    };
  } catch (err) {
    if (accumulators.length > 0) {
      await releaseLiveAudioAccumulators(accumulators);
    }
    if (isCancellationError(err)) {
      throw err;
    }

    return {
      status: 'failed',
      totalSegments: 0,
      completedSegments: session.completedSegments,
      skippedSegments: session.skippedSegments,
      timeline,
      failedSegment: {
        segmentIndex: -1,
        segmentId: `${session.sessionId}_fatal`,
        error: formatError(err),
        ...errorCodeField(err),
        retryCount: 0,
      },
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
    };
  }
}

async function cleanupTextTemporaries(
  tempIn?: OfflineTextBufferRef,
  tempOut?: OfflineTextBufferRef
): Promise<void> {
  if (tempIn) {
    await releasePipelineTextBuffer(tempIn.bufferId);
  }
  if (tempOut) {
    await releasePipelineTextBuffer(tempOut.bufferId);
  }
}

/** Reads the lang / emotion / event a consumer wrote to its part output. */
async function readPartLabels(
  bufferId: string,
  outInfo: OfflineTextBufferInfo
): Promise<PartLabelInfo> {
  const out: PartLabelInfo = {};
  if (outInfo.hasLang) {
    const lang = await getOfflineTextBufferLang(bufferId);
    if (lang) out.lang = lang;
  }
  if (outInfo.hasEmotion) {
    const emotion = await getOfflineTextBufferEmotion(bufferId);
    if (emotion) out.emotion = emotion;
  }
  if (outInfo.hasEvent) {
    const event = await getOfflineTextBufferEvent(bufferId);
    if (event) out.event = event;
  }
  return out;
}

/**
 * Runs `consumer` once per segment of `input` and joins the segment outputs into one audio buffer.
 *
 * Failures of the input or of a segment are returned as `status: 'failed'`
 * (or handled by `errorRecovery`); only cancellation rejects.
 * @throws {Error} `ORCHESTRATION_CANCELLED` — `config.signal` aborted before a
 *   segment or a retry started (`name: 'AbortError'`). A segment that is
 *   already running finishes first.
 */
export async function runOfflineAudioPipeline(
  input: OfflineAudioBufferIdSource,
  consumer: (
    segIn: OfflineAudioBufferRef,
    segOut: OfflineAudioBufferRef
  ) => Promise<void>,
  config: OrchestrationConfig = {}
): Promise<AudioToAudioOrchestrationResult<OfflineAudioBufferRef>> {
  const result = await runOfflineAudioSegmentLoop(
    input,
    1,
    async (segIn, segOuts) => {
      await consumer(segIn, segOuts[0]!);
    },
    config,
    'runOfflineAudioPipeline'
  );
  const { outputBuffer: outputBuffers, ...rest } = result;
  const [outputBuffer] = outputBuffers ?? [];
  return {
    ...rest,
    ...(outputBuffer != null ? { outputBuffer } : {}),
  };
}

/**
 * Runs `consumer` once per segment of `input` and joins the segment outputs into `outputCount` audio buffers.
 *
 * Failures of the input or of a segment are returned as `status: 'failed'`
 * (or handled by `errorRecovery`); only cancellation rejects.
 * @throws {Error} `ORCHESTRATION_CANCELLED` — `config.signal` aborted before a
 *   segment or a retry started (`name: 'AbortError'`). A segment that is
 *   already running finishes first.
 */
export async function runOfflineAudioMultiOutputPipeline(
  input: OfflineAudioBufferIdSource,
  outputCount: number,
  consumer: OfflineAudioSegmentConsumer,
  config: OrchestrationConfig = {}
): Promise<AudioToAudioOrchestrationResult<readonly OfflineAudioBufferRef[]>> {
  return runOfflineAudioSegmentLoop(
    input,
    outputCount,
    consumer,
    config,
    'runOfflineAudioMultiOutputPipeline'
  );
}

/**
 * Runs `consumer` once per segment of `input` and joins the segment outputs into one text buffer.
 *
 * Failures of the input or of a segment are returned as `status: 'failed'`
 * (or handled by `errorRecovery`); only cancellation rejects.
 * @throws {Error} `ORCHESTRATION_CANCELLED` — `config.signal` aborted before a
 *   segment or a retry started (`name: 'AbortError'`). A segment that is
 *   already running finishes first.
 */
export async function runOfflineTextPipeline(
  input: OfflineTextBufferIdSource,
  consumer: (
    segIn: OfflineTextBufferRef,
    segOut: OfflineTextBufferRef
  ) => Promise<void>,
  config: OrchestrationConfig = {}
): Promise<OrchestrationResult<OfflineTextBufferRef>> {
  const strategy = normalizeRecovery(config.errorRecovery);
  const maxRetries = normalizeRetryCount(config.maxRetriesPerSegment);
  const retryFallback = normalizeRetryFallback(config.retryExhaustedFallback);
  const overlapChars = Math.max(0, Math.trunc(config.overlapChars ?? 0));
  const skipPlaceholder = config.textSkipPlaceholder ?? '';

  const session = new OrchestrationSession(nextSessionId('text'));

  try {
    throwIfOrchestrationAborted(config.signal);
    const info = await getPipelineTextBufferInfo(input);
    if (info.kind !== 'offlineTextBuffer') {
      return {
        status: 'failed',
        totalSegments: 0,
        completedSegments: 0,
        skippedSegments: [],
        failedSegment: {
          segmentIndex: -1,
          segmentId: 'text_input_kind_mismatch',
          error:
            'ORCHESTRATION_INVALID_ARGUMENT: runOfflineTextPipeline expects an offline text buffer',
          retryCount: 0,
        },
        processingTimeMs: Date.now() - session.startedAtMs,
        linkMap: config.linkMap,
      };
    }

    const segments = await collectTextSegments(
      input,
      info,
      config,
      session.sessionId
    );
    const totalSegments = segments.length;
    const chunks: string[] = [];
    throwIfOrchestrationAborted(config.signal);

    session.start();

    for (const [i, seg] of segments.entries()) {
      throwIfOrchestrationAborted(config.signal);
      // A text segment has no duration (its length is UTF-16 units).
      const segDurationUs = 0;
      reportSegmentProgress(session, config, i, totalSegments, segDurationUs);

      let attempts = 0;
      let completed = false;
      while (!completed) {
        let tempIn: OfflineTextBufferRef | undefined;
        let tempOut: OfflineTextBufferRef | undefined;
        try {
          const { text: segText, overlapLength } =
            await resolveOfflineTextSegmentInput(input, seg, {
              overlapChars,
              segmentIndex: i,
              previousSegment: i > 0 ? segments[i - 1] : undefined,
            });

          if (!hasSynthesizableText(segText)) {
            session.addCompletedSegment();
            completed = true;
          } else {
            tempIn = await createOfflineTextBufferFromText(segText);
            tempOut = await createEmptyOfflineTextBuffer();

            await consumer(tempIn, tempOut);
            const outInfo = await getPipelineTextBufferInfo(tempOut.bufferId);
            if (outInfo.kind !== 'offlineTextBuffer') {
              throw sdkError(
                'ORCHESTRATION_CONSUMER_FAILED',
                'offline text consumer must write to an offline text output buffer'
              );
            }
            const outText =
              outInfo.utf16Length > 0
                ? await getOfflineTextBufferTextSlice(
                    tempOut.bufferId,
                    0,
                    outInfo.utf16Length
                  )
                : '';
            const previous = chunks[chunks.length - 1];
            const chunk = stripTextOverlap(
              outText,
              segText,
              overlapLength,
              previous
            );
            if (overlapLength && previous && /^\p{P}/u.test(chunk)) {
              chunks[chunks.length - 1] = previous.trimEnd();
            }
            chunks.push(chunk);
            session.addCompletedSegment();
            completed = true;
          }
        } catch (err) {
          if (isCancellationError(err)) throw err;
          const error = formatError(err);
          const code = errorCodeField(err);
          session.markRecovering();

          if (strategy === 'retry' && attempts < maxRetries) {
            throwIfOrchestrationAborted(config.signal);
            attempts += 1;
            reportSegmentProgress(
              session,
              config,
              i,
              totalSegments,
              segDurationUs
            );
            continue;
          }

          const exhaustedFallback =
            strategy === 'retry' ? retryFallback : strategy;

          if (exhaustedFallback === 'skip') {
            chunks.push(skipPlaceholder);
            session.addSkippedSegment({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            completed = true;
          } else if (exhaustedFallback === 'partial_result') {
            session.setFailedSegment({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            session.markCompleting();
            completed = true;
          } else {
            session.fail({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            completed = true;
          }
        } finally {
          await cleanupTextTemporaries(tempIn, tempOut);
        }
      }

      if (session.state === 'failed') {
        break;
      }
      if (session.state === 'completing') {
        break;
      }
    }

    if (session.state === 'failed') {
      return {
        status: 'failed',
        totalSegments: segments.length,
        completedSegments: session.completedSegments,
        skippedSegments: session.skippedSegments,
        ...(session.failedSegment
          ? { failedSegment: session.failedSegment }
          : {}),
        processingTimeMs: Date.now() - session.startedAtMs,
        linkMap: config.linkMap,
      };
    }

    session.markCompleting();
    const finalText = chunks.join('');
    const outputBuffer =
      finalText.length > 0
        ? await createOfflineTextBufferFromText(finalText)
        : await createEmptyOfflineTextBuffer();
    const status: 'complete' | 'partial' =
      session.failedSegment != null ? 'partial' : 'complete';

    session.markDone();
    return {
      outputBuffer,
      status,
      totalSegments: segments.length,
      completedSegments: session.completedSegments,
      skippedSegments: session.skippedSegments,
      ...(session.failedSegment
        ? { failedSegment: session.failedSegment }
        : {}),
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
    };
  } catch (err) {
    if (isCancellationError(err)) {
      throw err;
    }
    return {
      status: 'failed',
      totalSegments: 0,
      completedSegments: session.completedSegments,
      skippedSegments: session.skippedSegments,
      failedSegment: {
        segmentIndex: -1,
        segmentId: `${session.sessionId}_fatal`,
        error: formatError(err),
        ...errorCodeField(err),
        retryCount: 0,
      },
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
    };
  }
}

/**
 * Runs `consumer` once per segment of `input` and joins the segment audio into one audio buffer.
 *
 * Failures of the input or of a segment are returned as `status: 'failed'`
 * (or handled by `errorRecovery`); only cancellation rejects.
 * @throws {Error} `ORCHESTRATION_CANCELLED` — `config.signal` aborted before a
 *   segment or a retry started (`name: 'AbortError'`). A segment that is
 *   already running finishes first.
 */
export async function runOfflineTextToAudioPipeline(
  input: OfflineTextBufferIdSource,
  consumer: (
    segIn: OfflineTextBufferRef,
    segOut: OfflineAudioBufferRef,
    ctx: TextToAudioSegmentContext
  ) => Promise<void>,
  config: OrchestrationConfig & {
    sampleRate: number;
    channels?: number;
    /**
     * Called for a part with nothing to speak (only spaces), which the consumer never
     * sees, so a caller that reports progress from the consumer can count it too.
     */
    onNonSpeakableSegment?: (ctx: TextToAudioSegmentContext) => void;
  }
): Promise<TextToAudioOrchestrationResult> {
  const strategy = normalizeRecovery(config.errorRecovery);
  const maxRetries = normalizeRetryCount(config.maxRetriesPerSegment);
  const retryFallback = normalizeRetryFallback(config.retryExhaustedFallback);
  const overlapChars = Math.max(0, Math.trunc(config.overlapChars ?? 0));

  const sampleRate =
    Number.isFinite(config.sampleRate) && config.sampleRate > 0
      ? Math.trunc(config.sampleRate)
      : 0;
  const channelCount =
    Number.isFinite(config.channels) && (config.channels ?? 0) > 0
      ? Math.trunc(config.channels ?? 1)
      : 1;

  const session = new OrchestrationSession(nextSessionId('text_audio'));
  const segmentMappings: TextToAudioSegmentMapping[] = [];
  const timeline: TextToAudioTimelineSegment[] = [];

  let accumulator: LiveAudioBufferRef | undefined;
  let totalSamplesAppended = 0;

  if (sampleRate <= 0) {
    return {
      status: 'failed',
      totalSegments: 0,
      completedSegments: 0,
      skippedSegments: [],
      failedSegment: {
        segmentIndex: -1,
        segmentId: `${session.sessionId}_invalid_sample_rate`,
        error:
          'ORCHESTRATION_INVALID_ARGUMENT: runOfflineTextToAudioPipeline requires a positive sampleRate',
        retryCount: 0,
      },
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
      segmentMappings,
      timeline,
    };
  }

  if (channelCount !== 1) {
    return {
      status: 'failed',
      totalSegments: 0,
      completedSegments: 0,
      skippedSegments: [],
      failedSegment: {
        segmentIndex: -1,
        segmentId: `${session.sessionId}_invalid_channels`,
        error:
          'ORCHESTRATION_INVALID_ARGUMENT: runOfflineTextToAudioPipeline requires channels=1 (mono); OfflineTTS segment outputs are mono',
        retryCount: 0,
      },
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
      segmentMappings,
      timeline,
    };
  }

  const monoChannels = 1 as const;

  try {
    throwIfOrchestrationAborted(config.signal);
    const info = await getPipelineTextBufferInfo(input);
    if (info.kind !== 'offlineTextBuffer') {
      return {
        status: 'failed',
        totalSegments: 0,
        completedSegments: 0,
        skippedSegments: [],
        failedSegment: {
          segmentIndex: -1,
          segmentId: 'text_input_kind_mismatch',
          error:
            'ORCHESTRATION_INVALID_ARGUMENT: runOfflineTextToAudioPipeline expects an offline text buffer',
          retryCount: 0,
        },
        processingTimeMs: Date.now() - session.startedAtMs,
        linkMap: config.linkMap,
        segmentMappings,
        timeline,
      };
    }

    const segments = await collectTextSegments(
      input,
      info,
      config,
      session.sessionId
    );
    const totalSegments = segments.length;
    throwIfOrchestrationAborted(config.signal);
    const accumulatorSpoolPath = await resolveOrchestrationAccumulatorPath(
      session.sessionId
    );

    accumulator = await createSdkSpoolLiveAudioBuffer({
      sampleRate,
      channelCount: monoChannels,
      retention: {
        mode: 'path',
        path: accumulatorSpoolPath,
        trim: 'session',
      },
      segmentation: { mode: 'off' },
    });

    session.start();

    for (const [i, seg] of segments.entries()) {
      throwIfOrchestrationAborted(config.signal);
      // The segment's audio does not exist yet, and its text length is
      // UTF-16 units, not a duration.
      reportSegmentProgress(session, config, i, totalSegments, 0);
      const segStartSample = totalSamplesAppended;
      let segSkipped = false;
      let segFailed = false;

      let attempts = 0;
      let completed = false;
      while (!completed) {
        let tempIn: OfflineTextBufferRef | undefined;
        let tempOut: OfflineAudioBufferRef | undefined;
        try {
          const { text: segText } = await resolveOfflineTextSegmentInput(
            input,
            seg,
            {
              overlapChars,
              segmentIndex: i,
              previousSegment: i > 0 ? segments[i - 1] : undefined,
            }
          );

          if (!hasSynthesizableText(segText)) {
            try {
              config.onNonSpeakableSegment?.({
                segmentIndex: i,
                segmentCount: totalSegments,
                elapsedMs: Date.now() - session.startedAtMs,
              });
            } catch {
              // A failing callback must not fail the run.
            }
            segmentMappings.push({
              textSegmentId: seg.segmentId,
              speechSegmentId: `speech_tts_${session.sessionId}_${seg.segmentIndex}`,
              segmentIndex: seg.segmentIndex,
              text: segText,
            });
            session.addCompletedSegment();
            completed = true;
          } else {
            tempIn = await createOfflineTextBufferFromText(segText);
            tempOut = await createEmptyOfflineAudioBuffer(
              sampleRate,
              monoChannels
            );

            await consumer(tempIn, tempOut, {
              segmentIndex: i,
              segmentCount: totalSegments,
              elapsedMs: Date.now() - session.startedAtMs,
            });

            const outInfo = await getPipelineAudioBufferInfo(tempOut.bufferId);
            if (outInfo.kind !== 'offlinePcmBuffer') {
              throw sdkError(
                'ORCHESTRATION_CONSUMER_FAILED',
                'offline text-to-audio consumer must write to an offline audio output buffer'
              );
            }

            if (outInfo.numSamples > 0) {
              await appendOfflineToLiveAudioBuffer(
                accumulator.bufferId,
                tempOut.bufferId
              );
              totalSamplesAppended += outInfo.numSamples;
            }

            segmentMappings.push({
              textSegmentId: seg.segmentId,
              speechSegmentId: `speech_tts_${session.sessionId}_${seg.segmentIndex}`,
              segmentIndex: seg.segmentIndex,
              text: segText,
            });

            session.addCompletedSegment();
            completed = true;
          }
        } catch (err) {
          if (isCancellationError(err)) throw err;
          const error = formatError(err);
          const code = errorCodeField(err);
          session.markRecovering();

          if (strategy === 'retry' && attempts < maxRetries) {
            throwIfOrchestrationAborted(config.signal);
            attempts += 1;
            reportSegmentProgress(session, config, i, totalSegments, 0);
            continue;
          }

          const exhaustedFallback =
            strategy === 'retry' ? retryFallback : strategy;

          if (exhaustedFallback === 'skip') {
            const skipSilenceSamples = Math.max(0, Math.trunc(sampleRate / 10));
            if (skipSilenceSamples > 0) {
              appendSamplesToLiveAudioBuffer(
                accumulator.bufferId,
                new Float32Array(skipSilenceSamples * monoChannels),
                sampleRate
              );
              totalSamplesAppended += skipSilenceSamples;
            }
            segSkipped = true;
            session.addSkippedSegment({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            completed = true;
          } else if (exhaustedFallback === 'partial_result') {
            segFailed = true;
            session.setFailedSegment({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            session.markCompleting();
            completed = true;
          } else {
            session.fail({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            completed = true;
          }
        } finally {
          await cleanupTextTemporaries(tempIn, undefined);
          await cleanupAudioTemporaries(undefined, tempOut);
        }
      }

      if (!segFailed && session.state !== 'failed') {
        timeline.push({
          segmentIndex: seg.segmentIndex,
          utf16Start: seg.startOffset,
          utf16End: seg.endOffset,
          startSample: segStartSample,
          numSamples: totalSamplesAppended - segStartSample,
          skipped: segSkipped,
        });
      }

      if (session.state === 'failed') {
        break;
      }
      if (session.state === 'completing') {
        break;
      }
    }

    if (!accumulator) {
      throw sdkError('ORCHESTRATION_INTERNAL_ERROR', 'accumulator missing');
    }

    if (session.state === 'failed') {
      await releasePipelineAudioBuffer(accumulator.bufferId);
      return {
        status: 'failed',
        totalSegments: segments.length,
        completedSegments: session.completedSegments,
        skippedSegments: session.skippedSegments,
        ...(session.failedSegment
          ? { failedSegment: session.failedSegment }
          : {}),
        processingTimeMs: Date.now() - session.startedAtMs,
        linkMap: config.linkMap,
        segmentMappings,
        timeline,
      };
    }

    session.markCompleting();
    const outputBuffer = await finalizeAudioAccumulator(
      accumulator,
      sampleRate,
      totalSamplesAppended
    );
    const status: 'complete' | 'partial' =
      session.failedSegment != null ? 'partial' : 'complete';

    session.markDone();
    return {
      outputBuffer,
      status,
      totalSegments: segments.length,
      completedSegments: session.completedSegments,
      skippedSegments: session.skippedSegments,
      ...(session.failedSegment
        ? { failedSegment: session.failedSegment }
        : {}),
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
      segmentMappings,
      timeline,
    };
  } catch (err) {
    if (accumulator) {
      try {
        await releasePipelineAudioBuffer(accumulator.bufferId);
      } catch {
        // Ignore cleanup errors in terminal path.
      }
    }
    if (isCancellationError(err)) {
      throw err;
    }

    return {
      status: 'failed',
      totalSegments: 0,
      completedSegments: session.completedSegments,
      skippedSegments: session.skippedSegments,
      failedSegment: {
        segmentIndex: -1,
        segmentId: `${session.sessionId}_fatal`,
        error: formatError(err),
        ...errorCodeField(err),
        retryCount: 0,
      },
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
      segmentMappings,
      timeline,
    };
  }
}

/**
 * Reads the tokens, timestamps and durations (µs) a consumer wrote to its part
 * output and adds `offsetUs` (the part start in the input) to every timestamp.
 * Timestamps and durations are kept only when there is exactly one per token, so
 * the arrays never disagree in length.
 */
async function readPartTokenInfo(
  bufferId: string,
  outInfo: OfflineTextBufferInfo,
  offsetUs: number
): Promise<PartTokenInfo> {
  const tokenCount = outInfo.tokenCount ?? 0;
  if (tokenCount <= 0) return {};
  const tokens = await getOfflineTextBufferTokensSlice(bufferId, 0, tokenCount);
  const out: PartTokenInfo = { tokens };
  if (outInfo.timestampCount === tokens.length) {
    const timestamps = await getOfflineTextBufferTimestampsSlice(
      bufferId,
      0,
      outInfo.timestampCount
    );
    if (timestamps.length === tokens.length) {
      out.timestampsUs = timestamps.map((t) => t + offsetUs);
    }
  }
  if (outInfo.durationCount === tokens.length) {
    const durations = await getOfflineTextBufferDurationsSlice(
      bufferId,
      0,
      outInfo.durationCount
    );
    if (durations.length === tokens.length) out.durationsUs = durations;
  }
  return out;
}

/**
 * Runs `consumer` once per segment of `input` and joins the segment text into one text buffer.
 * `config.onSegment` gets the text of each completed segment as it finishes.
 *
 * Failures of the input or of a segment are returned as `status: 'failed'`
 * (or handled by `errorRecovery`); only cancellation rejects.
 * @throws {Error} `ORCHESTRATION_CANCELLED` — `config.signal` aborted before a
 *   segment or a retry started (`name: 'AbortError'`). A segment that is
 *   already running finishes first.
 */
export async function runOfflineAudioToTextPipeline(
  input: OfflineAudioBufferIdSource,
  consumer: (
    segIn: OfflineAudioBufferRef,
    segOut: OfflineTextBufferRef
  ) => Promise<void>,
  config: AudioToTextOrchestrationConfig = {}
): Promise<AudioToTextOrchestrationResult> {
  const strategy = normalizeRecovery(config.errorRecovery);
  const maxRetries = normalizeRetryCount(config.maxRetriesPerSegment);
  const retryFallback = normalizeRetryFallback(config.retryExhaustedFallback);
  const skipPlaceholder = config.textSkipPlaceholder ?? '';

  const session = new OrchestrationSession(nextSessionId('audio_text'));
  const chunks: string[] = [];
  const segmentMappings: AudioToTextSegmentMapping[] = [];

  try {
    throwIfOrchestrationAborted(config.signal);
    const info = await getPipelineAudioBufferInfo(input);
    if (info.kind !== 'offlinePcmBuffer') {
      return {
        status: 'failed',
        totalSegments: 0,
        completedSegments: 0,
        skippedSegments: [],
        failedSegment: {
          segmentIndex: -1,
          segmentId: 'audio_input_kind_mismatch',
          error:
            'ORCHESTRATION_INVALID_ARGUMENT: runOfflineAudioToTextPipeline expects an offline audio buffer',
          retryCount: 0,
        },
        processingTimeMs: Date.now() - session.startedAtMs,
        linkMap: config.linkMap,
        segmentMappings,
      };
    }

    const monoError = monoInputError(info, 'runOfflineAudioToTextPipeline');
    if (monoError) {
      return {
        status: 'failed',
        totalSegments: 0,
        completedSegments: 0,
        skippedSegments: [],
        failedSegment: {
          segmentIndex: -1,
          segmentId: 'audio_input_not_mono',
          error: monoError,
          retryCount: 0,
        },
        processingTimeMs: Date.now() - session.startedAtMs,
        linkMap: config.linkMap,
        segmentMappings,
      };
    }

    const segments = await collectSpeechSegments(
      input,
      info,
      config,
      session.sessionId
    );
    const totalSegments = segments.length;
    throwIfOrchestrationAborted(config.signal);

    session.start();

    for (const [i, seg] of segments.entries()) {
      throwIfOrchestrationAborted(config.signal);
      const segRange = speechSegmentTimeRange(seg, info.sampleRate);
      reportSegmentProgress(
        session,
        config,
        i,
        totalSegments,
        seg.durationUs ?? 0,
        segRange
      );

      let attempts = 0;
      let completed = false;
      let finished: AudioToTextSegmentResult | undefined;
      while (!completed) {
        let tempIn: OfflineAudioBufferRef | undefined;
        let tempOut: OfflineTextBufferRef | undefined;
        try {
          const segLength = Math.max(0, seg.endOffset - seg.startOffset);
          const segSamples =
            segLength > 0
              ? getOfflineAudioBufferSamplesSlice(
                  input,
                  seg.startOffset,
                  segLength
                )
              : new Float32Array(0);

          tempIn = createOfflineAudioBufferFromSamples(
            segSamples,
            info.sampleRate,
            info.channelCount,
            { targetSampleRateHz: 0 }
          );
          tempOut = await createEmptyOfflineTextBuffer();

          await consumer(tempIn, tempOut);

          const outInfo = await getPipelineTextBufferInfo(tempOut.bufferId);
          if (outInfo.kind !== 'offlineTextBuffer') {
            throw sdkError(
              'ORCHESTRATION_CONSUMER_FAILED',
              'offline audio-to-text consumer must write to an offline text output buffer'
            );
          }

          const outText =
            outInfo.utf16Length > 0
              ? await getOfflineTextBufferTextSlice(
                  tempOut.bufferId,
                  0,
                  outInfo.utf16Length
                )
              : '';

          const tokenInfo = await readPartTokenInfo(
            tempOut.bufferId,
            outInfo,
            segRange.startUs
          );
          const labelInfo = await readPartLabels(tempOut.bufferId, outInfo);

          const textSegmentId = `txtseg_${session.sessionId}_${seg.segmentIndex}`;
          chunks.push(outText);
          segmentMappings.push({
            speechSegmentId: seg.segmentId,
            textSegmentId,
            segmentIndex: seg.segmentIndex,
            text: outText,
            ...tokenInfo,
            ...labelInfo,
            durationUs: segRange.endUs - segRange.startUs,
          });
          finished = {
            segmentIndex: i,
            segmentCount: totalSegments,
            startUs: segRange.startUs,
            endUs: segRange.endUs,
            durationUs: segRange.endUs - segRange.startUs,
            text: outText,
            speechSegmentId: seg.segmentId,
            textSegmentId,
            ...tokenInfo,
            ...labelInfo,
          };
          session.addCompletedSegment();
          completed = true;
        } catch (err) {
          if (isCancellationError(err)) throw err;
          const error = formatError(err);
          const code = errorCodeField(err);
          session.markRecovering();

          if (strategy === 'retry' && attempts < maxRetries) {
            throwIfOrchestrationAborted(config.signal);
            attempts += 1;
            reportSegmentProgress(
              session,
              config,
              i,
              totalSegments,
              seg.durationUs ?? 0,
              segRange
            );
            continue;
          }

          const exhaustedFallback =
            strategy === 'retry' ? retryFallback : strategy;

          if (exhaustedFallback === 'skip') {
            chunks.push(skipPlaceholder);
            session.addSkippedSegment({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            completed = true;
          } else if (exhaustedFallback === 'partial_result') {
            session.setFailedSegment({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            session.markCompleting();
            completed = true;
          } else {
            session.fail({
              segmentIndex: seg.segmentIndex,
              segmentId: seg.segmentId,
              error,
              ...code,
              retryCount: attempts,
            });
            completed = true;
          }
        } finally {
          await cleanupAudioTemporaries(tempIn, undefined);
          await cleanupTextTemporaries(tempOut, undefined);
        }
      }

      if (finished && config.onSegment) {
        try {
          config.onSegment(finished);
        } catch {
          // A failing segment callback must not fail or interrupt the run.
        }
      }

      if (session.state === 'failed') {
        break;
      }
      if (session.state === 'completing') {
        break;
      }
    }

    if (session.state === 'failed') {
      return {
        status: 'failed',
        totalSegments: segments.length,
        completedSegments: session.completedSegments,
        skippedSegments: session.skippedSegments,
        ...(session.failedSegment
          ? { failedSegment: session.failedSegment }
          : {}),
        processingTimeMs: Date.now() - session.startedAtMs,
        linkMap: config.linkMap,
        segmentMappings,
      };
    }

    session.markCompleting();
    const finalText = chunks.join('');
    const outputBuffer =
      finalText.length > 0
        ? await createOfflineTextBufferFromText(finalText)
        : await createEmptyOfflineTextBuffer();
    const status: 'complete' | 'partial' =
      session.failedSegment != null ? 'partial' : 'complete';

    session.markDone();
    return {
      outputBuffer,
      status,
      totalSegments: segments.length,
      completedSegments: session.completedSegments,
      skippedSegments: session.skippedSegments,
      ...(session.failedSegment
        ? { failedSegment: session.failedSegment }
        : {}),
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
      segmentMappings,
    };
  } catch (err) {
    if (isCancellationError(err)) {
      throw err;
    }
    return {
      status: 'failed',
      totalSegments: 0,
      completedSegments: session.completedSegments,
      skippedSegments: session.skippedSegments,
      failedSegment: {
        segmentIndex: -1,
        segmentId: `${session.sessionId}_fatal`,
        error: formatError(err),
        ...errorCodeField(err),
        retryCount: 0,
      },
      processingTimeMs: Date.now() - session.startedAtMs,
      linkMap: config.linkMap,
      segmentMappings,
    };
  }
}
