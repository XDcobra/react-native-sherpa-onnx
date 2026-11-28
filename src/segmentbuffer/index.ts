import {
  NativeEventEmitter,
  NativeModules,
  TurboModuleRegistry,
} from 'react-native';
import type { Spec } from '../NativeSherpaOnnx';
import { resolvePipelineAudioBufferId } from '../audiobuffer';
import type { SpeechSegment } from '../segment/segment';
import { toSegmentReason, toSegmentSource } from '../segment/utils';
import { PipelineSegmentErrorCode } from './types';
import type {
  AlignmentSegmentPayload,
  AlignmentGranularity,
  AlignmentTimingMode,
  CreateEmptyOfflineSegmentBufferOptions,
  CreateEmptyLiveSegmentBufferOptions,
  LiveSegmentBufferInfo,
  LiveSegmentBufferRef,
  LiveSegmentBufferSpoolInfo,
  LiveSegmentBufferIdSource,
  LiveSegmentBufferRecordingSource,
  LiveSegmentBufferErrorEvent,
  LiveSegmentBufferSegmentAppendedEvent,
  OfflineSegmentBufferFromLiveMode,
  OfflineSegmentBufferIdSource,
  OfflineSegmentBufferInfo,
  OfflineSegmentBufferRef,
  PipelineSegmentBufferIdSource,
  PipelineSegmentBufferInfo,
  SegmentInput,
  SegmentMeta,
  SegmentKind,
  SpeechSegmentPayloadSource,
  SpeechSegmentPayload,
  SpeechSegmentMeta,
  AlignmentSegmentMeta,
  DiarizationSegmentPayload,
  DiarizationSegmentMeta,
  SegmentBufferSpoolingMode,
} from './types';
import { sdkError } from '../sdkError';

const getNative = (): Spec =>
  TurboModuleRegistry.getEnforcing<Spec>('SherpaOnnx');

const SEGMENT_BUFFER_ID_PATTERN =
  /^(seg_off|seg_live)_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;
const SEGMENT_KIND_VALUES = new Set<SegmentKind>([
  'speech',
  'alignment',
  'diarization',
]);
const ALIGNMENT_TIMING_MODE_VALUES = new Set<AlignmentTimingMode>([
  'proportional',
  'estimated',
  'accurate',
  'vad',
]);
const ALIGNMENT_GRANULARITY_VALUES = new Set<AlignmentGranularity>([
  'sentence',
  'word',
  'character',
]);
const ALIGNMENT_PAYLOAD_ALLOWED_KEYS = new Set([
  'text',
  'timingMode',
  'granularity',
  'confidence',
  'tokenMetadata',
  'wordMetadata',
  'languageHints',
]);
const SPEECH_PAYLOAD_ANNOTATION_KEYS = [
  '__annotationReason',
  '__annotationSource',
  '__annotationCreatedAtMs',
] as const;
const SPEECH_PAYLOAD_SOURCE_VALUES = new Set<SpeechSegmentPayloadSource>([
  'vad',
  'stt',
  'tts',
  'sid',
  'pyannote',
  'languageId',
  'audioTagging',
  'manual',
]);
const SPEECH_PAYLOAD_KEYS_BY_SOURCE: Record<
  SpeechSegmentPayloadSource,
  Set<string>
> = {
  vad: new Set([
    'source',
    'engine',
    'decision',
    'score',
    ...SPEECH_PAYLOAD_ANNOTATION_KEYS,
  ]),
  stt: new Set([
    'source',
    'transcript',
    'tokenCount',
    'isFinal',
    ...SPEECH_PAYLOAD_ANNOTATION_KEYS,
  ]),
  tts: new Set([
    'source',
    'text',
    'chunkIndex',
    'isFinalChunk',
    ...SPEECH_PAYLOAD_ANNOTATION_KEYS,
  ]),
  sid: new Set(['source', 'speakerName', ...SPEECH_PAYLOAD_ANNOTATION_KEYS]),
  pyannote: new Set(['source', ...SPEECH_PAYLOAD_ANNOTATION_KEYS]),
  languageId: new Set([
    'source',
    'lang',
    'confidence',
    ...SPEECH_PAYLOAD_ANNOTATION_KEYS,
  ]),
  audioTagging: new Set([
    'source',
    'primaryName',
    'events',
    ...SPEECH_PAYLOAD_ANNOTATION_KEYS,
  ]),
  manual: new Set(['source', ...SPEECH_PAYLOAD_ANNOTATION_KEYS]),
};

function assertValidSegmentBufferId(value: string, sourceName: string): string {
  const id = value.trim();
  if (!SEGMENT_BUFFER_ID_PATTERN.test(id)) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName} must be a pipeline segment buffer id in the form seg_off_<uuid> or seg_live_<uuid>; received "${value}".`
    );
  }
  return id;
}

function assertValidSegmentKind(
  value: unknown,
  sourceName: string
): SegmentKind {
  const kind = typeof value === 'string' ? value.trim() : '';
  if (SEGMENT_KIND_VALUES.has(kind as SegmentKind)) return kind as SegmentKind;
  throw new Error(
    `${
      PipelineSegmentErrorCode.INVALID_ARGUMENT
    }: ${sourceName} must be one of "speech", "alignment", or "diarization"; received "${String(
      value
    )}".`
  );
}

function assertAlignmentPayload(
  payload: unknown,
  sourceName: string
): AlignmentSegmentPayload {
  if (!payload || typeof payload !== 'object' || Array.isArray(payload)) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName} must be an object for alignment segments.`
    );
  }
  const obj = payload as Record<string, unknown>;
  for (const key of Object.keys(obj)) {
    if (!ALIGNMENT_PAYLOAD_ALLOWED_KEYS.has(key)) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.${key} is not allowed for alignment payloads.`
      );
    }
  }
  const text = typeof obj.text === 'string' ? obj.text.trim() : '';
  if (text.length === 0) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName}.text must be a non-empty string.`
    );
  }
  if (
    !ALIGNMENT_TIMING_MODE_VALUES.has(obj.timingMode as AlignmentTimingMode)
  ) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName}.timingMode must be one of proportional, estimated, accurate, vad.`
    );
  }
  if (
    !ALIGNMENT_GRANULARITY_VALUES.has(obj.granularity as AlignmentGranularity)
  ) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName}.granularity must be one of sentence, word, character.`
    );
  }
  if (
    obj.confidence !== undefined &&
    (typeof obj.confidence !== 'number' || !Number.isFinite(obj.confidence))
  ) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName}.confidence must be a finite number when provided.`
    );
  }
  if (
    obj.tokenMetadata !== undefined &&
    (typeof obj.tokenMetadata !== 'object' ||
      obj.tokenMetadata === null ||
      Array.isArray(obj.tokenMetadata))
  ) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName}.tokenMetadata must be an object when provided.`
    );
  }
  if (
    obj.wordMetadata !== undefined &&
    (typeof obj.wordMetadata !== 'object' ||
      obj.wordMetadata === null ||
      Array.isArray(obj.wordMetadata))
  ) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName}.wordMetadata must be an object when provided.`
    );
  }
  if (obj.languageHints !== undefined) {
    if (!Array.isArray(obj.languageHints)) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.languageHints must be an array of strings when provided.`
      );
    }
    if (!obj.languageHints.every((it) => typeof it === 'string' && it.trim())) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.languageHints must only contain non-empty strings.`
      );
    }
  }
  return obj as unknown as AlignmentSegmentPayload;
}

function assertSpeechPayload(
  payload: unknown,
  sourceName: string
): SpeechSegmentPayload {
  if (payload === undefined) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName} is required for speech segments and must include source discriminator.`
    );
  }
  if (
    typeof payload !== 'object' ||
    payload === null ||
    Array.isArray(payload)
  ) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName} must be an object when provided.`
    );
  }
  const obj = payload as Record<string, unknown>;
  const source = obj.source;
  if (!SPEECH_PAYLOAD_SOURCE_VALUES.has(source as SpeechSegmentPayloadSource)) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName}.source must be one of vad, stt, tts, sid, pyannote, languageId, audioTagging, manual.`
    );
  }
  const typedSource = source as SpeechSegmentPayloadSource;
  const allowedKeys = SPEECH_PAYLOAD_KEYS_BY_SOURCE[typedSource];
  for (const key of Object.keys(obj)) {
    if (!allowedKeys.has(key)) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.${key} is not allowed for speech source "${typedSource}".`
      );
    }
  }
  if (typedSource === 'vad') {
    if (obj.engine !== undefined && obj.engine !== 'vad') {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.engine must be "vad" when provided.`
      );
    }
    if (obj.decision !== undefined && obj.decision !== 'model') {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.decision must be "model" when provided.`
      );
    }
    if (
      obj.score !== undefined &&
      (typeof obj.score !== 'number' || !Number.isFinite(obj.score))
    ) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.score must be a finite number when provided.`
      );
    }
  } else if (typedSource === 'stt') {
    if (obj.transcript !== undefined && typeof obj.transcript !== 'string') {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.transcript must be a string when provided.`
      );
    }
    if (
      obj.tokenCount !== undefined &&
      (typeof obj.tokenCount !== 'number' ||
        !Number.isFinite(obj.tokenCount) ||
        !Number.isInteger(obj.tokenCount) ||
        obj.tokenCount < 0)
    ) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.tokenCount must be a non-negative integer when provided.`
      );
    }
    if (obj.isFinal !== undefined && typeof obj.isFinal !== 'boolean') {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.isFinal must be a boolean when provided.`
      );
    }
  } else if (typedSource === 'tts') {
    if (obj.text !== undefined && typeof obj.text !== 'string') {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.text must be a string when provided.`
      );
    }
    if (
      obj.chunkIndex !== undefined &&
      (typeof obj.chunkIndex !== 'number' ||
        !Number.isFinite(obj.chunkIndex) ||
        !Number.isInteger(obj.chunkIndex) ||
        obj.chunkIndex < 0)
    ) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.chunkIndex must be a non-negative integer when provided.`
      );
    }
    if (
      obj.isFinalChunk !== undefined &&
      typeof obj.isFinalChunk !== 'boolean'
    ) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.isFinalChunk must be a boolean when provided.`
      );
    }
  } else if (typedSource === 'sid') {
    if (!Object.prototype.hasOwnProperty.call(obj, 'speakerName')) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.speakerName is required for speech source "sid" (string or null).`
      );
    }
    if (obj.speakerName !== null && typeof obj.speakerName !== 'string') {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.speakerName must be a string or null.`
      );
    }
  } else if (typedSource === 'languageId') {
    if (
      !Object.prototype.hasOwnProperty.call(obj, 'lang') ||
      typeof obj.lang !== 'string' ||
      !obj.lang.trim()
    ) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.lang is required for speech source "languageId" (non-empty string).`
      );
    }
    if (
      obj.confidence !== undefined &&
      (typeof obj.confidence !== 'number' || !Number.isFinite(obj.confidence))
    ) {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.confidence must be a finite number when provided.`
      );
    }
  } else if (typedSource === 'audioTagging') {
    if (obj.primaryName !== undefined && typeof obj.primaryName !== 'string') {
      throw sdkError(
        PipelineSegmentErrorCode.INVALID_ARGUMENT,
        `${sourceName}.primaryName must be a string when provided.`
      );
    }
    if (obj.events !== undefined) {
      if (!Array.isArray(obj.events)) {
        throw sdkError(
          PipelineSegmentErrorCode.INVALID_ARGUMENT,
          `${sourceName}.events must be an array when provided.`
        );
      }
      for (let i = 0; i < obj.events.length; i++) {
        const ev = obj.events[i];
        if (ev == null || typeof ev !== 'object' || Array.isArray(ev)) {
          throw sdkError(
            PipelineSegmentErrorCode.INVALID_ARGUMENT,
            `${sourceName}.events[${i}] must be an object.`
          );
        }
        const row = ev as Record<string, unknown>;
        if (typeof row.name !== 'string') {
          throw sdkError(
            PipelineSegmentErrorCode.INVALID_ARGUMENT,
            `${sourceName}.events[${i}].name must be a string.`
          );
        }
        if (typeof row.index !== 'number' || !Number.isFinite(row.index)) {
          throw sdkError(
            PipelineSegmentErrorCode.INVALID_ARGUMENT,
            `${sourceName}.events[${i}].index must be a finite number.`
          );
        }
        if (typeof row.prob !== 'number' || !Number.isFinite(row.prob)) {
          throw sdkError(
            PipelineSegmentErrorCode.INVALID_ARGUMENT,
            `${sourceName}.events[${i}].prob must be a finite number.`
          );
        }
      }
    }
  }
  // pyannote: source-only payload
  return obj as unknown as SpeechSegmentPayload;
}

function assertValidSegmentInput(segment: SegmentInput): {
  kind: SegmentKind;
  payload?:
    | SpeechSegmentPayload
    | AlignmentSegmentPayload
    | DiarizationSegmentPayload;
} {
  const kind = assertValidSegmentKind(segment.kind ?? 'speech', 'segment.kind');
  if (kind === 'alignment') {
    return {
      kind,
      payload: assertAlignmentPayload(segment.payload, 'segment.payload'),
    };
  }
  if (kind === 'diarization') {
    return {
      kind,
      payload: assertDiarizationPayload(segment.payload, 'segment.payload'),
    };
  }
  return {
    kind,
    payload:
      segment.payload === undefined
        ? undefined
        : assertSpeechPayload(segment.payload, 'segment.payload'),
  };
}

function assertDiarizationPayload(
  value: unknown,
  sourceName: string
): DiarizationSegmentPayload {
  if (value == null || typeof value !== 'object' || Array.isArray(value)) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName} must be an object for kind "diarization".`
    );
  }
  const obj = value as Record<string, unknown>;
  if (obj.source !== 'diarization') {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName}.source must be "diarization".`
    );
  }
  if (typeof obj.speaker !== 'number' || !Number.isFinite(obj.speaker)) {
    throw sdkError(
      PipelineSegmentErrorCode.INVALID_ARGUMENT,
      `${sourceName}.speaker must be a finite number.`
    );
  }
  return {
    source: 'diarization',
    speaker: Math.trunc(obj.speaker),
  };
}

function normalizeSpoolingMode(value: unknown): SegmentBufferSpoolingMode {
  if (value === 'off' || value === 'auto' || value === 'on') return value;
  return 'off';
}

function mapSpoolInfo(raw: {
  spoolMode?: string;
  spoolEnabled?: boolean;
  spoolReady?: boolean;
  spoolBytes?: number;
  spoolPath?: string;
}): LiveSegmentBufferSpoolInfo {
  const mode = normalizeSpoolingMode(raw.spoolMode);
  return {
    mode,
    enabled: raw.spoolEnabled ?? mode !== 'off',
    ready: raw.spoolReady ?? false,
    bytes: raw.spoolBytes ?? 0,
    ...(typeof raw.spoolPath === 'string' && raw.spoolPath.length > 0
      ? { path: raw.spoolPath }
      : {}),
  };
}

function mapOfflineInfo(raw: {
  bufferId: string;
  kind: string;
  state: string;
  segmentCount?: number;
  sourceAudioBufferId?: string;
}): OfflineSegmentBufferInfo {
  return {
    bufferId: raw.bufferId,
    kind: 'offlineSegmentBuffer',
    state: 'immutable',
    segmentCount: raw.segmentCount ?? 0,
    ...(typeof raw.sourceAudioBufferId === 'string' &&
    raw.sourceAudioBufferId.length > 0
      ? { sourceAudioBufferId: raw.sourceAudioBufferId }
      : {}),
  };
}

function mapLiveInfo(raw: {
  bufferId: string;
  kind: string;
  state: string;
  segmentCount?: number;
  totalSegmentsWritten?: number;
  spoolMode?: string;
  spoolEnabled?: boolean;
  spoolReady?: boolean;
  spoolBytes?: number;
  spoolPath?: string;
}): LiveSegmentBufferInfo {
  return {
    bufferId: raw.bufferId,
    kind: 'liveSegmentBuffer',
    state: raw.state === 'finished' ? 'finished' : 'recording',
    segmentCount: raw.segmentCount ?? 0,
    totalSegmentsWritten: raw.totalSegmentsWritten ?? 0,
    spool: mapSpoolInfo(raw),
  };
}

function mapPipelineInfo(raw: {
  bufferId: string;
  kind: string;
  state: string;
  segmentCount?: number;
  sourceAudioBufferId?: string;
  totalSegmentsWritten?: number;
  spoolMode?: string;
  spoolEnabled?: boolean;
  spoolReady?: boolean;
  spoolBytes?: number;
  spoolPath?: string;
}): PipelineSegmentBufferInfo {
  if (raw.kind === 'liveSegmentBuffer') return mapLiveInfo(raw);
  return mapOfflineInfo(raw);
}

function normalizeOfflineFromLiveMode(
  mode: OfflineSegmentBufferFromLiveMode
): OfflineSegmentBufferFromLiveMode {
  if (mode === 'fullIfSpooled' || mode === 'windowSnapshot') {
    return mode;
  }
  throw new Error(
    `${
      PipelineSegmentErrorCode.INVALID_ARGUMENT
    }: mode must be 'fullIfSpooled' or 'windowSnapshot'; received "${String(
      mode
    )}".`
  );
}

/**
 * Resolve an offline segment buffer source to a native id.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — id is not `seg_off_<uuid>` or `seg_live_<uuid>`.
 */
export function resolveOfflineSegmentBufferId(
  source: OfflineSegmentBufferIdSource
): string {
  if (typeof source === 'object' && source !== null && 'info' in source) {
    return assertValidSegmentBufferId(
      String((source as OfflineSegmentBufferRef).bufferId),
      'offline segment buffer source'
    );
  }
  return assertValidSegmentBufferId(
    String(source),
    'offline segment buffer source'
  );
}

/**
 * Resolve a live segment buffer source to a native id.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — id is not `seg_off_<uuid>` or `seg_live_<uuid>`.
 */
export function resolveLiveSegmentBufferId(
  source: LiveSegmentBufferIdSource
): string {
  if (typeof source === 'object' && source !== null && 'info' in source) {
    return assertValidSegmentBufferId(
      String((source as LiveSegmentBufferRef).bufferId),
      'live segment buffer source'
    );
  }
  return assertValidSegmentBufferId(
    String(source),
    'live segment buffer source'
  );
}

/**
 * Resolve any pipeline segment buffer source to a native id.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — id is not `seg_off_<uuid>` or `seg_live_<uuid>`.
 */
export function resolvePipelineSegmentBufferId(
  source: PipelineSegmentBufferIdSource
): string {
  if (typeof source === 'object' && source !== null) {
    if ('info' in source) {
      return assertValidSegmentBufferId(
        String(
          (source as LiveSegmentBufferRef | OfflineSegmentBufferRef).bufferId
        ),
        'pipeline segment buffer source'
      );
    }
    if ('kind' in source && 'bufferId' in source) {
      return assertValidSegmentBufferId(
        String((source as PipelineSegmentBufferInfo).bufferId),
        'pipeline segment buffer source'
      );
    }
  }
  return assertValidSegmentBufferId(
    String(source),
    'pipeline segment buffer source'
  );
}

type NativeSubscription = { remove: () => void };

const segmentAppendedCallbacks = new Map<
  string,
  Set<(event: LiveSegmentBufferSegmentAppendedEvent) => void>
>();
const segmentErrorCallbacks = new Map<
  string,
  Set<(event: LiveSegmentBufferErrorEvent) => void>
>();
const lastSegmentIndexByBuffer = new Map<string, number>();

let segmentAppendedSub: NativeSubscription | null = null;
let segmentErrorSub: NativeSubscription | null = null;

function dispatchLiveSegmentNotify(
  event: LiveSegmentBufferSegmentAppendedEvent
): void {
  const cbs = segmentAppendedCallbacks.get(event.segmentBufferId);
  if (!cbs || cbs.size === 0) return;

  const last = lastSegmentIndexByBuffer.get(event.segmentBufferId);
  if (typeof last === 'number' && event.segmentIndex <= last) {
    return;
  }
  lastSegmentIndexByBuffer.set(event.segmentBufferId, event.segmentIndex);

  for (const cb of cbs) {
    try {
      cb(event);
    } catch {
      /* swallow callback errors */
    }
  }
}

function ensureLiveSegmentEventSubscriptions(): void {
  if (segmentAppendedSub && segmentErrorSub) return;
  const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);

  if (!segmentAppendedSub) {
    segmentAppendedSub = emitter.addListener(
      'pipelineLiveSegmentAppended',
      (raw: {
        segmentBufferId?: string;
        segmentId?: string;
        segmentIndex?: number;
        totalSegments?: number;
        sourceAudioBufferId?: string;
        kind?: string;
        startSample?: number;
        endSample?: number;
        sampleRate?: number;
        durationUs?: number;
        confidence?: number;
      }) => {
        const segmentBufferId = raw?.segmentBufferId;
        if (!segmentBufferId) return;
        if (typeof raw.segmentIndex !== 'number') return;

        const eventKind = assertValidSegmentKind(
          raw.kind ?? 'speech',
          'event.kind'
        );
        const segmentIndex = Math.trunc(raw.segmentIndex);
        const event: LiveSegmentBufferSegmentAppendedEvent = {
          segmentBufferId,
          segmentIndex,
          totalSegments:
            typeof raw.totalSegments === 'number'
              ? Math.trunc(raw.totalSegments)
              : Math.max(1, segmentIndex + 1),
          kind: eventKind,
          segmentId: typeof raw.segmentId === 'string' ? raw.segmentId : '',
          sourceAudioBufferId:
            typeof raw.sourceAudioBufferId === 'string'
              ? raw.sourceAudioBufferId
              : '',
          startSample:
            typeof raw.startSample === 'number'
              ? Math.trunc(raw.startSample)
              : 0,
          endSample:
            typeof raw.endSample === 'number' ? Math.trunc(raw.endSample) : 0,
          sampleRate:
            typeof raw.sampleRate === 'number' ? Math.trunc(raw.sampleRate) : 0,
          durationUs:
            typeof raw.durationUs === 'number' ? Math.round(raw.durationUs) : 0,
          ...(typeof raw.confidence === 'number'
            ? { confidence: raw.confidence }
            : {}),
        };
        dispatchLiveSegmentNotify(event);
      }
    );
  }

  if (!segmentErrorSub) {
    segmentErrorSub = emitter.addListener(
      'pipelineLiveSegmentError',
      (raw: { segmentBufferId?: string; message?: string }) => {
        const id = raw?.segmentBufferId;
        if (typeof id !== 'string' || id.length === 0) return;
        const cbs = segmentErrorCallbacks.get(id);
        if (!cbs || cbs.size === 0) return;
        const e: LiveSegmentBufferErrorEvent = {
          segmentBufferId: id,
          message: raw?.message ?? 'Unknown live segment buffer error',
        };
        for (const cb of cbs) cb(e);
      }
    );
  }
}

function registerLiveSegmentBufferCallbacks(
  segmentBufferId: string,
  callbacks: {
    onSegmentAppended?: (event: LiveSegmentBufferSegmentAppendedEvent) => void;
    onError?: (event: LiveSegmentBufferErrorEvent) => void;
  }
): () => void {
  if (callbacks.onSegmentAppended) {
    ensureLiveSegmentEventSubscriptions();
    let set = segmentAppendedCallbacks.get(segmentBufferId);
    if (!set) {
      set = new Set();
      segmentAppendedCallbacks.set(segmentBufferId, set);
    }
    set.add(callbacks.onSegmentAppended);
  }
  if (callbacks.onError) {
    ensureLiveSegmentEventSubscriptions();
    let setE = segmentErrorCallbacks.get(segmentBufferId);
    if (!setE) {
      setE = new Set();
      segmentErrorCallbacks.set(segmentBufferId, setE);
    }
    setE.add(callbacks.onError);
  }
  return () => {
    if (callbacks.onSegmentAppended) {
      const set = segmentAppendedCallbacks.get(segmentBufferId);
      if (set) {
        set.delete(callbacks.onSegmentAppended);
        if (set.size === 0) segmentAppendedCallbacks.delete(segmentBufferId);
      }
    }
    if (callbacks.onError) {
      const setE = segmentErrorCallbacks.get(segmentBufferId);
      if (setE) {
        setE.delete(callbacks.onError);
        if (setE.size === 0) segmentErrorCallbacks.delete(segmentBufferId);
      }
    }
  };
}

/**
 * Subscribe to live segment-buffer events without creating a new buffer.
 * Used by SID live `onLabeled` (native worker → segmentAppended → JS).
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed live segment buffer id.
 */
export function subscribeLiveSegmentBufferEvents(
  liveBufferId: LiveSegmentBufferIdSource,
  callbacks: {
    onSegmentAppended?: (event: LiveSegmentBufferSegmentAppendedEvent) => void;
    onError?: (event: LiveSegmentBufferErrorEvent) => void;
  }
): () => void {
  const id = resolveLiveSegmentBufferId(liveBufferId);
  return registerLiveSegmentBufferCallbacks(id, callbacks);
}

/**
 * Create a recording live segment buffer.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — optional `sourceAudioBufferId` is malformed.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — native rejected create options.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native create failed.
 */
export async function createEmptyLiveSegmentBuffer(
  options: CreateEmptyLiveSegmentBufferOptions = {}
): Promise<LiveSegmentBufferRef> {
  const sa = options.streamEvents?.segmentAppended;
  const emitSegmentAppendedEvents =
    sa !== undefined ? sa.enabled === true : Boolean(options.onSegmentAppended);
  const segmentEventMinIntervalMs =
    sa !== undefined
      ? typeof sa.minIntervalMs === 'number' &&
        Number.isFinite(sa.minIntervalMs)
        ? Math.max(0, Math.trunc(sa.minIntervalMs))
        : 0
      : 0;

  const sourceAudioBufferId =
    options.sourceAudioBufferId !== undefined
      ? resolvePipelineAudioBufferId(options.sourceAudioBufferId)
      : undefined;

  const raw = await getNative().createLiveSegmentBuffer({
    sourceAudioBufferId,
    maxSegments: options.maxSegments,
    spoolingMode: options.spooling?.mode,
    spoolingPath: options.spooling?.path,
    spoolingTemporary: options.spooling?.temporary,
    spoolingThresholdBytes: options.spooling?.thresholdBytes,
    emitSegmentAppendedEvents,
    segmentEventMinIntervalMs,
  });

  const segmentBufferId = raw.bufferId as string;

  const unsubscribeEvents = registerLiveSegmentBufferCallbacks(
    segmentBufferId,
    {
      onSegmentAppended: options.onSegmentAppended,
      onError: options.onError,
    }
  );

  return {
    info: mapLiveInfo(raw),
    bufferId: raw.bufferId as LiveSegmentBufferRef['bufferId'],
    unsubscribeEvents,
  };
}

/**
 * Create an empty immutable offline segment buffer.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — optional `sourceAudioBufferId` is malformed.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native create failed.
 */
export async function createEmptyOfflineSegmentBuffer(
  options: CreateEmptyOfflineSegmentBufferOptions = {}
): Promise<OfflineSegmentBufferRef> {
  const sourceAudioBufferId =
    options.sourceAudioBufferId !== undefined
      ? resolvePipelineAudioBufferId(options.sourceAudioBufferId)
      : undefined;

  const raw = await getNative().createEmptyOfflineSegmentBuffer({
    sourceAudioBufferId,
  });
  return {
    info: mapOfflineInfo(raw),
    bufferId: raw.bufferId as OfflineSegmentBufferRef['bufferId'],
  };
}

/**
 * Append a speech, alignment, or diarization segment to a recording live buffer.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed id, kind, or payload.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — `sourceAudioBufferId` is malformed.
 * @throws {Error} `SEGMENT_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native append failed.
 */
export async function appendLiveSegment(
  buffer: LiveSegmentBufferRecordingSource,
  segment: SegmentInput
): Promise<{ segmentId: string; segmentIndex: number }> {
  const id =
    typeof buffer === 'object' && buffer !== null && 'info' in buffer
      ? resolveLiveSegmentBufferId(buffer as LiveSegmentBufferRef)
      : assertValidSegmentBufferId(
          String(buffer),
          'live segment buffer recording source'
        );
  const sourceAudioBufferId = resolvePipelineAudioBufferId(
    segment.sourceAudioBufferId
  );

  const normalized = assertValidSegmentInput(segment);
  return getNative().appendLiveSegment(
    id,
    normalized.kind,
    sourceAudioBufferId,
    segment.startSample,
    segment.endSample,
    segment.sampleRate,
    segment.durationUs,
    segment.confidence,
    normalized.payload as unknown as Record<string, unknown> | undefined
  );
}

/**
 * Finalize a live segment buffer (recording → finished).
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed live id.
 * @throws {Error} `SEGMENT_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native finalize failed.
 */
export async function finalizeLiveSegmentBuffer(
  buffer: LiveSegmentBufferRecordingSource
): Promise<void> {
  const id =
    typeof buffer === 'object' && buffer !== null && 'info' in buffer
      ? resolveLiveSegmentBufferId(buffer as LiveSegmentBufferRef)
      : assertValidSegmentBufferId(
          String(buffer),
          'live segment buffer recording source'
        );
  await getNative().finalizeLiveSegmentBuffer(id);
}

/**
 * Snapshot a live segment buffer into a new immutable offline buffer.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed id or invalid `mode`.
 * @throws {Error} `SEGMENT_BUFFER_NOT_FOUND` — live buffer was released.
 * @throws {Error} `SEGMENT_INVALID_STATE` — live buffer is not snapshottable.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native create failed.
 */
export async function createOfflineSegmentBufferFromLive(
  liveBuffer: LiveSegmentBufferIdSource,
  mode: OfflineSegmentBufferFromLiveMode = 'fullIfSpooled'
): Promise<OfflineSegmentBufferRef> {
  const id = resolveLiveSegmentBufferId(liveBuffer);
  const normalizedMode = normalizeOfflineFromLiveMode(mode);
  const raw = await getNative().createOfflineSegmentBufferFromLive(
    id,
    normalizedMode
  );
  return {
    info: mapOfflineInfo(raw),
    bufferId: raw.bufferId as OfflineSegmentBufferRef['bufferId'],
  };
}

/**
 * Fill an empty offline segment buffer from a live buffer (no-op if already populated).
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed id or invalid `mode`.
 * @throws {Error} `SEGMENT_BUFFER_NOT_FOUND` — target or live buffer was released.
 * @throws {Error} `SEGMENT_INVALID_STATE` — target is not empty or live is not snapshottable.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native populate failed.
 */
export async function populateOfflineSegmentBufferIfEmpty(
  targetBuffer: OfflineSegmentBufferIdSource,
  liveBuffer: LiveSegmentBufferIdSource,
  mode: OfflineSegmentBufferFromLiveMode = 'fullIfSpooled'
): Promise<void> {
  const targetId = resolveOfflineSegmentBufferId(targetBuffer);
  const liveId = resolveLiveSegmentBufferId(liveBuffer);
  const normalizedMode = normalizeOfflineFromLiveMode(mode);
  await getNative().populateOfflineSegmentBufferIfEmpty(
    targetId,
    liveId,
    normalizedMode
  );
}

/**
 * Get metadata for any pipeline segment buffer.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed buffer id.
 * @throws {Error} `SEGMENT_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native info lookup failed.
 */
export async function getPipelineSegmentBufferInfo(
  buffer: PipelineSegmentBufferIdSource
): Promise<PipelineSegmentBufferInfo> {
  const id = resolvePipelineSegmentBufferId(buffer);
  const raw = await getNative().getPipelineSegmentBufferInfo(id);
  return mapPipelineInfo(raw);
}

/** Max segments returned by one TurboModule getter call; paginate for more. */
const SEGMENT_TM_MAX_PAGE_COUNT = 4096;

/**
 * Read committed segments from an offline segment buffer.
 * Returns at most {@link SEGMENT_TM_MAX_PAGE_COUNT} records per call — paginate with `start` for more.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed id or invalid returned payload.
 * @throws {Error} `SEGMENT_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `SEGMENT_SLICE_INVALID` — start or count is out of range.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native read failed.
 */
export async function getOfflineSegmentBufferSegments(
  buffer: OfflineSegmentBufferIdSource,
  start = 0,
  maxCount = SEGMENT_TM_MAX_PAGE_COUNT
): Promise<SegmentMeta[]> {
  const id = resolveOfflineSegmentBufferId(buffer);
  const requested =
    maxCount === undefined || maxCount === null || Number.isNaN(maxCount)
      ? SEGMENT_TM_MAX_PAGE_COUNT
      : maxCount;
  const sliceMaxCount = Math.min(
    Math.max(0, requested),
    SEGMENT_TM_MAX_PAGE_COUNT
  );
  const raw = await getNative().getOfflineSegmentBufferSegments(
    id,
    start,
    sliceMaxCount
  );
  return raw.segments.map((segment) => {
    const kind = assertValidSegmentKind(segment.kind, 'segment.kind');
    const base = {
      id: segment.id,
      kind,
      sourceAudioBufferId: segment.sourceAudioBufferId,
      startSample: segment.startSample,
      endSample: segment.endSample,
      sampleRate: segment.sampleRate,
      durationUs: segment.durationUs,
      ...(segment.confidence != null ? { confidence: segment.confidence } : {}),
      ...(typeof segment.reason === 'string' && segment.reason.length > 0
        ? { reason: segment.reason }
        : {}),
      ...(typeof segment.source === 'string' && segment.source.length > 0
        ? { source: segment.source }
        : {}),
      ...(typeof segment.createdAtMs === 'number' &&
      Number.isFinite(segment.createdAtMs)
        ? { createdAtMs: Math.trunc(segment.createdAtMs) }
        : {}),
    };
    if (kind === 'alignment') {
      const payload =
        segment.payload != null
          ? assertAlignmentPayload(segment.payload, 'segment.payload')
          : undefined;
      return {
        ...base,
        ...(payload !== undefined ? { payload } : {}),
      } as AlignmentSegmentMeta;
    }
    if (kind === 'diarization') {
      const payload =
        segment.payload != null
          ? assertDiarizationPayload(segment.payload, 'segment.payload')
          : undefined;
      return {
        ...base,
        ...(payload !== undefined ? { payload } : {}),
      } as DiarizationSegmentMeta;
    }
    const payload =
      segment.payload != null
        ? assertSpeechPayload(segment.payload, 'segment.payload')
        : undefined;
    return {
      ...base,
      ...(payload !== undefined ? { payload } : {}),
    } as SpeechSegmentMeta;
  });
}

/**
 * Read committed segments from a live segment buffer.
 * Returns at most {@link SEGMENT_TM_MAX_PAGE_COUNT} records per call — paginate with `startIndex` for more.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed id or invalid returned payload.
 * @throws {Error} `SEGMENT_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `SEGMENT_SLICE_INVALID` — start or count is out of range.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native read failed.
 */
export async function getLiveSegmentBufferSegments(
  liveBuffer: LiveSegmentBufferIdSource,
  startIndex: number,
  maxCount: number
): Promise<SegmentMeta[]> {
  const id = resolveLiveSegmentBufferId(liveBuffer);
  const requested =
    maxCount === undefined || maxCount === null || Number.isNaN(maxCount)
      ? SEGMENT_TM_MAX_PAGE_COUNT
      : maxCount;
  const sliceMaxCount = Math.min(
    Math.max(0, requested),
    SEGMENT_TM_MAX_PAGE_COUNT
  );
  const raw = await getNative().getLiveSegmentBufferSegments(
    id,
    startIndex,
    sliceMaxCount
  );
  return raw.segments.map((segment) => {
    const kind = assertValidSegmentKind(segment.kind, 'segment.kind');
    const base = {
      id: segment.id,
      kind,
      sourceAudioBufferId: segment.sourceAudioBufferId,
      startSample: segment.startSample,
      endSample: segment.endSample,
      sampleRate: segment.sampleRate,
      durationUs: segment.durationUs,
      ...(segment.confidence != null ? { confidence: segment.confidence } : {}),
      ...(typeof segment.reason === 'string' && segment.reason.length > 0
        ? { reason: segment.reason }
        : {}),
      ...(typeof segment.source === 'string' && segment.source.length > 0
        ? { source: segment.source }
        : {}),
      ...(typeof segment.createdAtMs === 'number' &&
      Number.isFinite(segment.createdAtMs)
        ? { createdAtMs: Math.trunc(segment.createdAtMs) }
        : {}),
    };
    if (kind === 'alignment') {
      const payload =
        segment.payload != null
          ? assertAlignmentPayload(segment.payload, 'segment.payload')
          : undefined;
      return {
        ...base,
        ...(payload !== undefined ? { payload } : {}),
      } as AlignmentSegmentMeta;
    }
    if (kind === 'diarization') {
      const payload =
        segment.payload != null
          ? assertDiarizationPayload(segment.payload, 'segment.payload')
          : undefined;
      return {
        ...base,
        ...(payload !== undefined ? { payload } : {}),
      } as DiarizationSegmentMeta;
    }
    const payload =
      segment.payload != null
        ? assertSpeechPayload(segment.payload, 'segment.payload')
        : undefined;
    return {
      ...base,
      ...(payload !== undefined ? { payload } : {}),
    } as SpeechSegmentMeta;
  });
}

/**
 * Return the number of committed segments in a live segment buffer.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed live id.
 * @throws {Error} `SEGMENT_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native count failed.
 */
export async function getLiveSegmentBufferSegmentCount(
  liveBuffer: LiveSegmentBufferIdSource
): Promise<number> {
  const id = resolveLiveSegmentBufferId(liveBuffer);
  return getNative().getLiveSegmentBufferSegmentCount(id);
}

/**
 * Release any pipeline segment buffer.
 * @throws {Error} `SEGMENT_INVALID_ARGUMENT` — malformed buffer id.
 * @throws {Error} `SEGMENT_INTERNAL_ERROR` — native release failed.
 */
export async function releasePipelineSegmentBuffer(
  buffer: PipelineSegmentBufferIdSource
): Promise<void> {
  const id = resolvePipelineSegmentBufferId(buffer);
  segmentAppendedCallbacks.delete(id);
  segmentErrorCallbacks.delete(id);
  lastSegmentIndexByBuffer.delete(id);
  await getNative().releasePipelineSegmentBuffer(id);
}

/**
 * Pull one committed segment for a notify-only appended event.
 */
export async function readLiveSegment(
  event: LiveSegmentBufferSegmentAppendedEvent
): Promise<SegmentMeta | undefined> {
  const segments = await getLiveSegmentBufferSegments(
    event.segmentBufferId,
    event.segmentIndex,
    1
  );
  return segments[0];
}

/**
 * Map a notify event (+ optional pulled SegmentMeta) into a domain SpeechSegment
 * for audio-side product callbacks.
 */
export function liveSegmentNotifyToSpeechSegment(
  event: LiveSegmentBufferSegmentAppendedEvent,
  meta?: SegmentMeta,
  annotation?: {
    reason?: string;
    source?: string;
    createdAtMs?: number;
  }
): SpeechSegment {
  const reason = toSegmentReason(
    annotation?.reason ??
      (typeof meta?.reason === 'string' ? meta.reason : undefined)
  );
  const source = toSegmentSource(
    annotation?.source ??
      (typeof meta?.source === 'string' ? meta.source : undefined)
  );
  const createdAtMs =
    typeof annotation?.createdAtMs === 'number'
      ? Math.trunc(annotation.createdAtMs)
      : typeof meta?.createdAtMs === 'number'
      ? Math.trunc(meta.createdAtMs)
      : Date.now();

  return {
    segmentId:
      event.segmentId || `seg_${event.segmentBufferId}_${event.segmentIndex}`,
    domain: 'speech',
    startOffset: event.startSample,
    endOffset: event.endSample,
    reason,
    source,
    createdAtMs,
    segmentIndex: event.segmentIndex,
    sourceAudioBufferId: event.sourceAudioBufferId,
    sampleRate: event.sampleRate,
    durationUs: event.durationUs,
    ...(typeof event.confidence === 'number'
      ? { confidence: event.confidence }
      : {}),
    ...(meta?.payload != null ? { meta: { payload: meta.payload } } : {}),
  };
}

export type {
  AlignmentTimingMode,
  AlignmentGranularity,
  AlignmentSegmentPayload,
  DiarizationSegmentMeta,
  DiarizationSegmentPayload,
  DiarizationSegmentInput,
  SpeechSegmentPayload,
  SpeechSegmentPayloadSource,
  SpeakerIdentificationSpeechSegmentPayload,
  PyannoteSpeechSegmentPayload,
  LanguageIdSpeechSegmentPayload,
  AudioTaggingSpeechSegmentPayload,
  VadSpeechSegmentPayload,
  PipelineSegmentBufferKind,
  SegmentKind,
  SegmentMeta,
  SegmentInput,
  SegmentBufferSpoolingMode,
  SegmentBufferSpoolingOptions,
  LiveSegmentBufferSpoolInfo,
  OfflineSegmentBufferState,
  LiveSegmentBufferState,
  OfflineSegmentBufferInfo,
  LiveSegmentBufferInfo,
  PipelineSegmentBufferInfo,
  OfflineSegmentBufferHandle,
  LiveSegmentBufferHandleRecording,
  LiveSegmentBufferHandleFinished,
  LiveSegmentBufferHandle,
  OfflineSegmentBufferRef,
  LiveSegmentBufferRef,
  OfflineSegmentBufferIdSource,
  LiveSegmentBufferIdSource,
  PipelineSegmentBufferIdSource,
  LiveSegmentBufferRecordingSource,
  OfflineSegmentBufferFromLiveMode,
  CreateEmptyLiveSegmentBufferOptions,
  CreateEmptyOfflineSegmentBufferOptions,
  LiveSegmentBufferSegmentAppendedEvent,
  LiveSegmentBufferErrorEvent,
  PipelineSegmentErrorCodeValue,
} from './types';
export { PipelineSegmentErrorCode } from './types';
export type { StreamEventSpec } from '../pipeline/streamEvents';
