/**
 * Pipeline audio buffers — public API for react-native-sherpa-onnx/audiobuffer.
 *
 * Two core buffer types:
 * - Offline: immutable, fully populated PCM data
 * - Live: streaming PCM with ring buffer, spool, mic capture
 *
 * Buffers are pipeline building blocks: pass handles to STT, TTS, Enhancement, Alignment, PCM Player.
 */

import {
  NativeEventEmitter,
  NativeModules,
  TurboModuleRegistry,
} from 'react-native';
import type { Spec } from '../NativeSherpaOnnx';
import {
  advanceAudioCommitStart,
  annotateSpeechSegment,
  consumeSpeechSegmentAnnotation,
  getLiveAudioSegmentation,
  registerAttachedSegmentationEngine,
  normalizeSegmentationMode,
  registerLiveAudioSegmentation,
  releaseSegmentationStateForBuffer,
  setAssociatedAudioSegmentBuffer,
} from '../segment/runtime-state';
import type { SpeechSegment } from '../segment/segment';
import {
  installJsi as installJSIBindings,
  isJsiAvailable,
  requireJsi,
} from './jsi';
import { PipelineAudioErrorCode } from './types';
import type {
  OfflineAudioBufferInfo,
  OfflineAudioBufferRef,
  LiveAudioBufferInfo,
  LiveAudioBufferRef,
  LiveAudioBufferFinishedRef,
  PipelineAudioBufferInfo,
  OfflineBufferHandle,
  LiveBufferHandleRecording,
  LiveBufferHandleFinished,
  OfflineAudioBufferIdSource,
  LiveAudioBufferIdSource,
  PipelineAudioBufferIdSource,
  LiveAudioBufferRecordingSource,
  CreateEmptyLiveAudioBufferOptions,
  OfflineFromLiveOptions,
  OfflineFromOfflineOptions,
  OfflineFromDifferenceOptions,
  OfflineTransferFromLiveMode,
  LiveAudioBufferCallbacks,
  LiveAudioBufferFramesAppendedEvent,
  LiveAudioBufferSegmentEvent,
  LiveAudioBufferErrorEvent,
  LiveAudioMicInputChangedEvent,
  LiveAudioMicPausedEvent,
  LiveAudioMicResumedEvent,
  MicCaptureState,
  LiveAudioMicInterruptionEndedEvent,
  LiveAudioIngressSource,
  LiveAudioPipelineWriter,
  OfflineFromSamplesOptions,
  DecodeProgressEvent,
} from './types';
import { sdkError } from '../sdkError';

const getNative = (): Spec =>
  TurboModuleRegistry.getEnforcing<Spec>('SherpaOnnx');

const AUDIO_BUFFER_ID_PATTERN =
  /^(off|live)_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;

let opIdCounter = 0;
const DEFAULT_PIPELINE_SAMPLE_RATE_HZ = 16000;

const DEFAULT_SPEECH_SEGMENTATION_POLICY = {
  evaluator: 'speech_energy_silence' as const,
  silenceThresholdMs: 500,
  energyThresholdDb: -40,
  minSegmentMs: 1000,
  maxSegmentMs: 30000,
  hangoverMs: 300,
};

const INGRESS_SOURCES = new Set<LiveAudioIngressSource>([
  'mic',
  'append',
  'append_offline',
  'file_ingest',
]);

const PIPELINE_WRITERS = new Set<LiveAudioPipelineWriter>([
  'enhancement',
  'tts',
  'separation',
]);

function parseLiveFramesAppendedEvent(
  liveBufferId: string,
  rawEvent: {
    appendKind?: string;
    ingressSource?: string;
    pipelineWriter?: string;
    sampleRate?: number;
    frameCount?: number;
    totalSamplesWritten?: number;
  }
): LiveAudioBufferFramesAppendedEvent | null {
  const base = {
    liveBufferId,
    sampleRate: rawEvent.sampleRate ?? 0,
    frameCount: rawEvent.frameCount ?? 0,
    totalSamplesWritten: rawEvent.totalSamplesWritten ?? 0,
  };

  if (rawEvent.appendKind === 'ingress') {
    const ingressSource = rawEvent.ingressSource;
    if (
      typeof ingressSource !== 'string' ||
      !INGRESS_SOURCES.has(ingressSource as LiveAudioIngressSource)
    ) {
      return null;
    }
    return {
      ...base,
      appendKind: 'ingress',
      ingressSource: ingressSource as LiveAudioIngressSource,
    };
  }

  if (rawEvent.appendKind === 'pipeline') {
    const pipelineWriter = rawEvent.pipelineWriter;
    if (
      typeof pipelineWriter !== 'string' ||
      !PIPELINE_WRITERS.has(pipelineWriter as LiveAudioPipelineWriter)
    ) {
      return null;
    }
    return {
      ...base,
      appendKind: 'pipeline',
      pipelineWriter: pipelineWriter as LiveAudioPipelineWriter,
    };
  }

  if (rawEvent.appendKind === 'mixed') {
    return { ...base, appendKind: 'mixed' };
  }

  return null;
}

function createInvalidAudioBufferIdError(
  sourceName: string,
  rawValue: string
): Error {
  return sdkError(
    PipelineAudioErrorCode.INVALID_ARGUMENT,
    `${sourceName} must be a pipeline audio buffer id in the form off_<uuid> or live_<uuid>; received "${rawValue}".`
  );
}

function assertValidAudioBufferId(value: string, sourceName: string): string {
  const id = value.trim();
  if (!AUDIO_BUFFER_ID_PATTERN.test(id)) {
    throw createInvalidAudioBufferIdError(sourceName, value);
  }
  return id;
}

function resolveOfflineAudioBufferId(
  source: OfflineAudioBufferIdSource
): string {
  if (typeof source === 'object' && source !== null && 'info' in source) {
    return assertValidAudioBufferId(
      String((source as OfflineAudioBufferRef).bufferId),
      'offline audio buffer source'
    );
  }
  return assertValidAudioBufferId(
    String(source),
    'offline audio buffer source'
  );
}

function resolveLiveAudioBufferId(source: LiveAudioBufferIdSource): string {
  if (typeof source === 'object' && source !== null && 'info' in source) {
    return assertValidAudioBufferId(
      String((source as LiveAudioBufferRef).bufferId),
      'live audio buffer source'
    );
  }
  return assertValidAudioBufferId(String(source), 'live audio buffer source');
}

function resolvePipelineAudioBufferId(
  source: PipelineAudioBufferIdSource
): string {
  if (typeof source === 'object' && source !== null) {
    if ('info' in source) {
      return assertValidAudioBufferId(
        String((source as OfflineAudioBufferRef | LiveAudioBufferRef).bufferId),
        'pipeline audio buffer source'
      );
    }
    if ('kind' in source && 'bufferId' in source) {
      return assertValidAudioBufferId(
        String((source as PipelineAudioBufferInfo).bufferId),
        'pipeline audio buffer source'
      );
    }
  }
  return assertValidAudioBufferId(
    String(source),
    'pipeline audio buffer source'
  );
}

function getFloat32ArrayBuffer(samples: Float32Array): ArrayBuffer {
  const backing = samples.buffer;
  if (
    backing instanceof ArrayBuffer &&
    samples.byteOffset === 0 &&
    samples.byteLength === backing.byteLength
  ) {
    return backing;
  }

  // Preserve only the visible view when caller passes a subarray.
  const copy = new Float32Array(samples.length);
  copy.set(samples);
  return copy.buffer;
}

/** An omitted or 0 target keeps the source rate; a negative or non-finite one is an error. */
function assertTargetSampleRateHz(targetSampleRateHz: unknown): void {
  if (
    targetSampleRateHz !== undefined &&
    (typeof targetSampleRateHz !== 'number' ||
      !Number.isFinite(targetSampleRateHz) ||
      targetSampleRateHz < 0)
  ) {
    throw sdkError(
      PipelineAudioErrorCode.INVALID_ARGUMENT,
      'targetSampleRateHz must be a finite number >= 0'
    );
  }
}

function resolveTargetSampleRateHz(
  targetSampleRateHz: number | undefined,
  defaultValue: number
): number {
  return targetSampleRateHz === undefined ? defaultValue : targetSampleRateHz;
}

function resolveOfflineFromSamplesArgs(
  channelCountOrOptions?: number | OfflineFromSamplesOptions,
  options?: OfflineFromSamplesOptions
): { channelCount: number; options: OfflineFromSamplesOptions | undefined } {
  if (typeof channelCountOrOptions === 'number') {
    return { channelCount: channelCountOrOptions, options };
  }
  return {
    channelCount: 1,
    options: channelCountOrOptions,
  };
}

type NativeSubscription = { remove: () => void };

const framesCallbacks = new Map<
  string,
  Set<(event: LiveAudioBufferFramesAppendedEvent) => void>
>();
const errorCallbacks = new Map<
  string,
  Set<(event: LiveAudioBufferErrorEvent) => void>
>();
const segmentCallbacks = new Map<
  string,
  Set<(event: LiveAudioBufferSegmentEvent) => void>
>();

type MicEventCallbacks = {
  inputChanged: Set<(event: LiveAudioMicInputChangedEvent) => void>;
  paused: Set<(event: LiveAudioMicPausedEvent) => void>;
  resumed: Set<(event: LiveAudioMicResumedEvent) => void>;
  interruptionEnded: Set<(event: LiveAudioMicInterruptionEndedEvent) => void>;
};
const micCallbacks = new Map<string, MicEventCallbacks>();
let micSubscription: NativeSubscription | null = null;

let framesSubscription: NativeSubscription | null = null;
let errorSubscription: NativeSubscription | null = null;
let segmentSubscription: NativeSubscription | null = null;

function toSegmentReason(
  raw: unknown
):
  | 'endpoint'
  | 'punctuation'
  | 'length_limit'
  | 'vad_boundary'
  | 'energy_silence'
  | 'manual_commit'
  | 'finalize'
  | 'policy_checkpoint' {
  return raw === 'endpoint' ||
    raw === 'punctuation' ||
    raw === 'length_limit' ||
    raw === 'vad_boundary' ||
    raw === 'energy_silence' ||
    raw === 'manual_commit' ||
    raw === 'finalize' ||
    raw === 'policy_checkpoint'
    ? raw
    : 'manual_commit';
}

function toSegmentSource(
  raw: unknown
): 'segmentation_engine' | 'manual' | 'external' {
  return raw === 'segmentation_engine' || raw === 'manual' || raw === 'external'
    ? raw
    : 'manual';
}

/** Routes a raw `pipelineLiveMicEvent` to the callbacks of its live buffer. */
function dispatchMicEvent(rawEvent: {
  type?: string;
  liveBufferId?: string;
  input?: { id?: unknown; name?: unknown; kind?: unknown } | null;
  reason?: string;
  shouldResume?: boolean;
}): void {
  const liveBufferId = rawEvent?.liveBufferId;
  if (!liveBufferId) return;
  const callbacks = micCallbacks.get(liveBufferId);
  if (!callbacks) return;

  if (rawEvent.type === 'inputChanged') {
    const raw = rawEvent.input;
    const event: LiveAudioMicInputChangedEvent = {
      liveBufferId,
      input: raw
        ? {
            id: String(raw.id ?? ''),
            name: String(raw.name ?? ''),
            kind: String(raw.kind ?? 'unknown'),
          }
        : null,
      reason:
        rawEvent.reason === 'rebuild' || rawEvent.reason === 'resume'
          ? rawEvent.reason
          : 'routeChange',
    };
    for (const cb of callbacks.inputChanged) cb(event);
  } else if (rawEvent.type === 'paused') {
    const event: LiveAudioMicPausedEvent = {
      liveBufferId,
      reason:
        rawEvent.reason === 'user' || rawEvent.reason === 'input_lost'
          ? rawEvent.reason
          : 'interruption',
    };
    for (const cb of callbacks.paused) cb(event);
  } else if (rawEvent.type === 'resumed') {
    const event: LiveAudioMicResumedEvent = { liveBufferId };
    for (const cb of callbacks.resumed) cb(event);
  } else if (rawEvent.type === 'interruptionEnded') {
    const event: LiveAudioMicInterruptionEndedEvent = {
      liveBufferId,
      shouldResume: rawEvent.shouldResume === true,
    };
    for (const cb of callbacks.interruptionEnded) cb(event);
  }
}

function ensureLiveEventSubscriptions(): void {
  if (
    framesSubscription &&
    errorSubscription &&
    segmentSubscription &&
    micSubscription
  )
    return;

  const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);

  if (!micSubscription) {
    micSubscription = emitter.addListener(
      'pipelineLiveMicEvent',
      dispatchMicEvent
    );
  }

  if (!framesSubscription) {
    framesSubscription = emitter.addListener(
      'pipelineLiveAudioChunk',
      (rawEvent: {
        liveBufferId?: string;
        appendKind?: string;
        ingressSource?: string;
        pipelineWriter?: string;
        sampleRate?: number;
        frameCount?: number;
        totalSamplesWritten?: number;
      }) => {
        const liveBufferId = rawEvent?.liveBufferId;
        if (!liveBufferId) return;

        const callbacks = framesCallbacks.get(liveBufferId);
        if (!callbacks || callbacks.size === 0) return;

        const event = parseLiveFramesAppendedEvent(liveBufferId, rawEvent);
        if (!event) return;

        for (const cb of callbacks) {
          cb(event);
        }
      }
    );
  }

  if (!errorSubscription) {
    errorSubscription = emitter.addListener(
      'pipelineLiveAudioError',
      (rawEvent: {
        liveBufferId?: string;
        message?: string;
        code?: string;
      }) => {
        const event: LiveAudioBufferErrorEvent = {
          liveBufferId: rawEvent?.liveBufferId,
          message: rawEvent?.message ?? 'Unknown live audio buffer error',
          ...(typeof rawEvent?.code === 'string'
            ? { code: rawEvent.code }
            : {}),
        };

        const targetLiveBufferId = event.liveBufferId;
        if (targetLiveBufferId) {
          const callbacks = errorCallbacks.get(targetLiveBufferId);
          if (!callbacks || callbacks.size === 0) return;
          for (const cb of callbacks) {
            cb(event);
          }
          return;
        }

        // If liveBufferId is missing, broadcast to all registered error listeners.
        for (const callbacks of errorCallbacks.values()) {
          for (const cb of callbacks) {
            cb(event);
          }
        }
      }
    );
  }

  if (!segmentSubscription) {
    segmentSubscription = emitter.addListener(
      'pipelineLiveSegmentAppended',
      (rawEvent: {
        segmentBufferId?: string;
        sourceAudioBufferId?: string;
        segmentId?: string;
        segmentIndex?: number;
        totalSegments?: number;
        startSample?: number;
        endSample?: number;
        sampleRate?: number;
        durationUs?: number;
        confidence?: number;
        reason?: string;
        source?: string;
        createdAtMs?: number;
      }) => {
        const sourceAudioBufferId = rawEvent?.sourceAudioBufferId;
        if (!sourceAudioBufferId) return;

        const callbacks = segmentCallbacks.get(sourceAudioBufferId);
        if (!callbacks || callbacks.size === 0) return;

        const segmentId =
          typeof rawEvent.segmentId === 'string' ? rawEvent.segmentId : '';
        const segmentIndex =
          typeof rawEvent.segmentIndex === 'number'
            ? Math.trunc(rawEvent.segmentIndex)
            : 0;
        const eventReason = toSegmentReason(rawEvent.reason);
        const eventSource = toSegmentSource(rawEvent.source);
        const eventCreatedAtMs =
          typeof rawEvent.createdAtMs === 'number'
            ? Math.trunc(rawEvent.createdAtMs)
            : Date.now();

        if (segmentId.length > 0 && rawEvent.reason && rawEvent.source) {
          annotateSpeechSegment(
            segmentId,
            {
              reason: eventReason,
              source: eventSource,
              createdAtMs: eventCreatedAtMs,
              segmentIndex,
            },
            sourceAudioBufferId
          );
        }

        const annotation =
          segmentId.length > 0
            ? consumeSpeechSegmentAnnotation(segmentId)
            : undefined;

        const reason = annotation?.reason ?? eventReason;
        const source = annotation?.source ?? eventSource;
        const createdAtMs = annotation?.createdAtMs ?? eventCreatedAtMs;

        const totalSegments =
          typeof rawEvent.totalSegments === 'number'
            ? Math.trunc(rawEvent.totalSegments)
            : Math.max(1, segmentIndex + 1);

        // Notify-only: no embedded SpeechSegment / payload. Pull SegmentMeta via
        // segmentbuffer `readLiveSegment` when needed (avoid bridge dump).
        const event: LiveAudioBufferSegmentEvent = {
          liveBufferId: sourceAudioBufferId,
          segmentBufferId:
            typeof rawEvent.segmentBufferId === 'string'
              ? rawEvent.segmentBufferId
              : '',
          segmentId,
          segmentIndex,
          totalSegments,
          startSample:
            typeof rawEvent.startSample === 'number'
              ? Math.trunc(rawEvent.startSample)
              : 0,
          endSample:
            typeof rawEvent.endSample === 'number'
              ? Math.trunc(rawEvent.endSample)
              : 0,
          sampleRate:
            typeof rawEvent.sampleRate === 'number'
              ? Math.trunc(rawEvent.sampleRate)
              : 0,
          durationUs:
            typeof rawEvent.durationUs === 'number'
              ? Math.round(rawEvent.durationUs)
              : 0,
          reason,
          source,
          createdAtMs,
          ...(typeof rawEvent.confidence === 'number'
            ? { confidence: rawEvent.confidence }
            : {}),
        };

        for (const cb of callbacks) {
          cb(event);
        }
      }
    );
  }
}

/**
 * Map a notify-only live-audio segment event into a domain SpeechSegment
 * for product callbacks (enhancement / TTS / separation).
 */
export function liveAudioNotifyToSpeechSegment(
  event: LiveAudioBufferSegmentEvent
): SpeechSegment {
  const reason = toSegmentReason(event.reason);
  const source = toSegmentSource(event.source);
  const createdAtMs =
    typeof event.createdAtMs === 'number'
      ? Math.trunc(event.createdAtMs)
      : Date.now();

  return {
    segmentId:
      event.segmentId ||
      `seg_${event.segmentBufferId || event.liveBufferId}_${
        event.segmentIndex
      }`,
    domain: 'speech',
    startOffset: event.startSample,
    endOffset: event.endSample,
    reason,
    source,
    createdAtMs,
    segmentIndex: event.segmentIndex,
    sourceAudioBufferId: event.liveBufferId,
    sampleRate: event.sampleRate,
    durationUs: event.durationUs,
    ...(typeof event.confidence === 'number'
      ? { confidence: event.confidence }
      : {}),
  };
}

function maybeTearDownLiveEventSubscriptions(): void {
  const hasFrameCallbacks = [...framesCallbacks.values()].some(
    (set) => set.size > 0
  );
  const hasErrorCallbacks = [...errorCallbacks.values()].some(
    (set) => set.size > 0
  );
  const hasSegmentCallbacks = [...segmentCallbacks.values()].some(
    (set) => set.size > 0
  );

  const hasMicCallbacks = [...micCallbacks.values()].some(
    (set) =>
      set.inputChanged.size > 0 ||
      set.paused.size > 0 ||
      set.resumed.size > 0 ||
      set.interruptionEnded.size > 0
  );

  if (
    hasFrameCallbacks ||
    hasErrorCallbacks ||
    hasSegmentCallbacks ||
    hasMicCallbacks
  )
    return;

  micSubscription?.remove();
  micSubscription = null;
  framesSubscription?.remove();
  errorSubscription?.remove();
  segmentSubscription?.remove();
  framesSubscription = null;
  errorSubscription = null;
  segmentSubscription = null;
}

function addFramesCallback(
  liveBufferId: string,
  callback: (event: LiveAudioBufferFramesAppendedEvent) => void
): void {
  const set = framesCallbacks.get(liveBufferId) ?? new Set();
  set.add(callback);
  framesCallbacks.set(liveBufferId, set);
}

function addErrorCallback(
  liveBufferId: string,
  callback: (event: LiveAudioBufferErrorEvent) => void
): void {
  const set = errorCallbacks.get(liveBufferId) ?? new Set();
  set.add(callback);
  errorCallbacks.set(liveBufferId, set);
}

function addSegmentCallback(
  liveBufferId: string,
  callback: (event: LiveAudioBufferSegmentEvent) => void
): void {
  const set = segmentCallbacks.get(liveBufferId) ?? new Set();
  set.add(callback);
  segmentCallbacks.set(liveBufferId, set);
}

function clearLiveAudioBufferCallbacks(liveBufferId: string): void {
  framesCallbacks.delete(liveBufferId);
  errorCallbacks.delete(liveBufferId);
  segmentCallbacks.delete(liveBufferId);
  micCallbacks.delete(liveBufferId);
  maybeTearDownLiveEventSubscriptions();
}

/**
 * Subscribe callbacks for a live audio buffer.
 * Returns an unsubscribe function.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — id is not `off_<uuid>` or `live_<uuid>`.
 */
export function subscribeLiveAudioBufferEvents(
  liveBufferId: LiveAudioBufferIdSource,
  callbacks: LiveAudioBufferCallbacks
): () => void {
  ensureLiveEventSubscriptions();
  const id = resolveLiveAudioBufferId(liveBufferId);

  if (callbacks.onFramesAppended) {
    addFramesCallback(id, callbacks.onFramesAppended);
  }
  if (callbacks.onError) {
    addErrorCallback(id, callbacks.onError);
  }
  if (callbacks.onSegment) {
    addSegmentCallback(id, callbacks.onSegment);
  }
  if (
    callbacks.onMicInputChanged ||
    callbacks.onMicPaused ||
    callbacks.onMicResumed ||
    callbacks.onMicInterruptionEnded
  ) {
    const set = micCallbacks.get(id) ?? {
      inputChanged: new Set(),
      paused: new Set(),
      resumed: new Set(),
      interruptionEnded: new Set(),
    };
    if (callbacks.onMicInputChanged)
      set.inputChanged.add(callbacks.onMicInputChanged);
    if (callbacks.onMicPaused) set.paused.add(callbacks.onMicPaused);
    if (callbacks.onMicResumed) set.resumed.add(callbacks.onMicResumed);
    if (callbacks.onMicInterruptionEnded)
      set.interruptionEnded.add(callbacks.onMicInterruptionEnded);
    micCallbacks.set(id, set);
  }

  return () => {
    const micSet = micCallbacks.get(id);
    if (micSet) {
      if (callbacks.onMicInputChanged)
        micSet.inputChanged.delete(callbacks.onMicInputChanged);
      if (callbacks.onMicPaused) micSet.paused.delete(callbacks.onMicPaused);
      if (callbacks.onMicResumed) micSet.resumed.delete(callbacks.onMicResumed);
      if (callbacks.onMicInterruptionEnded)
        micSet.interruptionEnded.delete(callbacks.onMicInterruptionEnded);
      if (
        micSet.inputChanged.size === 0 &&
        micSet.paused.size === 0 &&
        micSet.resumed.size === 0 &&
        micSet.interruptionEnded.size === 0
      ) {
        micCallbacks.delete(id);
      }
    }
    if (callbacks.onFramesAppended) {
      const frameSet = framesCallbacks.get(id);
      frameSet?.delete(callbacks.onFramesAppended);
      if (frameSet && frameSet.size === 0) {
        framesCallbacks.delete(id);
      }
    }
    if (callbacks.onError) {
      const errorSet = errorCallbacks.get(id);
      errorSet?.delete(callbacks.onError);
      if (errorSet && errorSet.size === 0) {
        errorCallbacks.delete(id);
      }
    }
    if (callbacks.onSegment) {
      const segmentSet = segmentCallbacks.get(id);
      segmentSet?.delete(callbacks.onSegment);
      if (segmentSet && segmentSet.size === 0) {
        segmentCallbacks.delete(id);
      }
    }

    maybeTearDownLiveEventSubscriptions();
  };
}

async function commitFinalizeSegmentIfNeeded(
  liveBufferId: string
): Promise<void> {
  const segmentationMode = normalizeSegmentationMode(
    getLiveAudioSegmentation(liveBufferId)?.mode,
    'off'
  );
  if (segmentationMode !== 'manual') return;

  const info = await getPipelineAudioBufferInfo(liveBufferId);
  if (info.kind !== 'livePcmBuffer') return;

  const state = getLiveAudioSegmentation(liveBufferId);
  const startSample = state?.nextCommitStartSample ?? 0;
  const endSample = Math.trunc(info.totalSamplesWritten);
  if (endSample <= startSample) return;

  let segmentBufferId = state?.associatedSegmentBufferId;
  if (!segmentBufferId) {
    const created = await getNative().createLiveSegmentBuffer({
      sourceAudioBufferId: liveBufferId,
      emitSegmentAppendedEvents: true,
      segmentEventMinIntervalMs: 0,
    });
    segmentBufferId = created.bufferId;
    setAssociatedAudioSegmentBuffer(liveBufferId, segmentBufferId);
  }

  const durationUs = Math.round(
    ((endSample - startSample) * 1_000_000) / info.sampleRate
  );
  await getNative().appendLiveSegment(
    segmentBufferId,
    'speech',
    liveBufferId,
    startSample,
    endSample,
    info.sampleRate,
    durationUs,
    undefined,
    {
      source: 'manual',
      __annotationReason: 'finalize',
      __annotationSource: 'manual',
      __annotationCreatedAtMs: Date.now(),
    }
  );
  advanceAudioCommitStart(liveBufferId, endSample);
}

// ==================== Offline Audio Buffer ====================

/**
 * Decode an audio file into an immutable offline pipeline buffer.
 *
 * Accepts any audio format supported by FFmpeg (wav, mp3, flac, aac, opus, ogg, etc.).
 * Format is auto-detected from file content (no format hint needed).
 *
 * Small files are stored in memory; decoded PCM above a device threshold is
 * file-backed (memory-mapped, no full memory load). The threshold is 8 MiB on a
 * device with 3–6 GB RAM, scaled ×0.75 / ×1.5 / ×2 for less / up to 12 GB / more
 * RAM, and kept within 4–32 MiB; `info.storageKind` tells which one a buffer got.
 *
 * File source resolution uses the fileio resolver for all FileSource kinds.
 * Decode + resample + downmix happen in a single native pass (FFmpeg + SwrContext).
 *
 * `options.targetSampleRateHz` semantics:
 * - omitted / undefined -> defaults to 16000 Hz
 * - 0 -> keep source sample rate
 * - > 0 -> force that target sample rate
 *
 * @param source - Any FileSource: fs, app, contentUri, securityScoped, pad.
 * @param options - Decode options (sample rate, mono, cancellation, progress).
 * @returns Immutable offline buffer reference.
 * @throws {Error} `DECODE_CANCELLED` — `signal` already aborted or decode was cancelled.
 * @throws {Error} `DECODE_NOT_FOUND` — file was not found or fd is invalid.
 * @throws {Error} `DECODE_OPEN_FAILED` — FFmpeg could not open or probe the input.
 * @throws {Error} `DECODE_NO_AUDIO_STREAM` — container has no audio stream.
 * @throws {Error} `DECODE_CODEC_UNSUPPORTED` — decoder init failed (unsupported codec).
 * @throws {Error} `DECODE_FAILED` — decode loop failed (corrupt frames or read error).
 * @throws {Error} `DECODE_RESAMPLE_FAILED` — resample or downmix setup failed.
 * @throws {Error} `DECODE_EMPTY` — decode produced no PCM.
 * @throws {Error} `DECODE_INVALID_SOURCE` — `FileSource` could not be opened for decode.
 * @throws {Error} `DECODE_INTERNAL_ERROR` — native decode failed internally.
 */
export async function createOfflineAudioBufferFromFile(
  source: import('../fileio/types').FileSource,
  options?: import('./types').AudioDecodeOptions
): Promise<OfflineAudioBufferRef> {
  const operationId = `decode_${Date.now()}_${++opIdCounter}`;
  const targetSampleRateHz = resolveTargetSampleRateHz(
    options?.targetSampleRateHz,
    DEFAULT_PIPELINE_SAMPLE_RATE_HZ
  );
  const forceMono = options?.forceMono ?? true;
  const allowDemuxerAutoProbe = options?.allowDemuxerAutoProbe ?? true;

  let progressSubscription: NativeSubscription | null = null;
  let abortHandler: (() => void) | null = null;

  try {
    if (options?.onProgress) {
      const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
      const onProgress = options.onProgress;
      progressSubscription = emitter.addListener(
        'decodeProgress',
        (raw: unknown) => {
          const event = raw as DecodeProgressEvent & { operationId?: string };
          if (event.operationId === operationId) {
            onProgress({
              framesDecoded: event.framesDecoded,
              totalFramesEstimate: event.totalFramesEstimate,
              percent: event.percent,
              sourceSampleRate: event.sourceSampleRate,
              sourceChannels: event.sourceChannels,
            });
          }
        }
      );
    }

    if (options?.signal) {
      if (options.signal.aborted) {
        throw Object.assign(new Error('Operation cancelled'), {
          code: 'DECODE_CANCELLED',
        });
      }
      abortHandler = () => {
        getNative().cancelDecode(operationId);
      };
      options.signal.addEventListener('abort', abortHandler);
    }

    const result = await getNative().decodeFileToOfflineBuffer(
      source as any,
      targetSampleRateHz,
      forceMono,
      allowDemuxerAutoProbe,
      operationId
    );
    const info = result as unknown as OfflineAudioBufferInfo;
    return { info, bufferId: info.bufferId as OfflineBufferHandle };
  } finally {
    progressSubscription?.remove();
    if (abortHandler && options?.signal) {
      options.signal.removeEventListener('abort', abortHandler);
    }
  }
}

/**
 * Create an offline audio buffer from Float32 PCM samples.
 *
 * `inputSampleRateHz` is the natural source rate of `samples`.
 * `options.targetSampleRateHz` semantics:
 * - omitted / undefined -> defaults to 16000 Hz
 * - 0 -> keep `inputSampleRateHz`
 * - > 0 -> resample to that target rate before writing to the buffer
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — `inputSampleRateHz` or `targetSampleRateHz` is ≤ 0 when resampling.
 * @throws {Error} `AUDIO_JSI_NOT_INSTALLED` — JSI bindings are not available.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — JSI returned unparseable buffer info.
 */
export function createOfflineAudioBufferFromSamples(
  samples: Float32Array,
  inputSampleRateHz: number,
  channelCount?: number
): OfflineAudioBufferRef;
export function createOfflineAudioBufferFromSamples(
  samples: Float32Array,
  inputSampleRateHz: number,
  options?: OfflineFromSamplesOptions
): OfflineAudioBufferRef;
export function createOfflineAudioBufferFromSamples(
  samples: Float32Array,
  inputSampleRateHz: number,
  channelCount: number,
  options: OfflineFromSamplesOptions
): OfflineAudioBufferRef;
export function createOfflineAudioBufferFromSamples(
  samples: Float32Array,
  inputSampleRateHz: number,
  channelCountOrOptions?: number | OfflineFromSamplesOptions,
  options?: OfflineFromSamplesOptions
): OfflineAudioBufferRef {
  const resolved = resolveOfflineFromSamplesArgs(
    channelCountOrOptions,
    options
  );
  const targetSampleRateHz = resolveTargetSampleRateHz(
    resolved.options?.targetSampleRateHz,
    DEFAULT_PIPELINE_SAMPLE_RATE_HZ
  );
  const outputSampleRateHz =
    targetSampleRateHz > 0 ? targetSampleRateHz : inputSampleRateHz;
  const resample = outputSampleRateHz !== inputSampleRateHz;
  if (resample) {
    if (!Number.isFinite(inputSampleRateHz) || inputSampleRateHz <= 0) {
      throw sdkError(
        PipelineAudioErrorCode.INVALID_ARGUMENT,
        `inputSampleRateHz must be > 0.`
      );
    }
    if (!Number.isFinite(outputSampleRateHz) || outputSampleRateHz <= 0) {
      throw sdkError(
        PipelineAudioErrorCode.INVALID_ARGUMENT,
        `targetSampleRateHz must be > 0 when forcing resampling.`
      );
    }
  }

  // Resampling happens natively (band-limited with FFmpeg linked).
  const jsi = requireJsi();
  const json = jsi.createOfflineFromSamples(
    getFloat32ArrayBuffer(samples),
    inputSampleRateHz,
    resolved.channelCount,
    resample ? Math.trunc(outputSampleRateHz) : 0
  );

  let info: OfflineAudioBufferInfo;
  try {
    info = JSON.parse(json) as OfflineAudioBufferInfo;
  } catch {
    throw sdkError(
      PipelineAudioErrorCode.INTERNAL_ERROR,
      `Failed to parse offline buffer info from JSI.`
    );
  }

  return { info, bufferId: info.bufferId as OfflineBufferHandle };
}

/**
 * Create an offline audio buffer from a live buffer.
 *
 * - `mode: "fullIfSpooled"` (default): **moves** the recording into the new
 *   offline buffer (a spool is adopted or read in place, no duplication; only a
 *   live buffer created with `retention: 'none'` has no spool, its ring is
 *   copied). The live buffer must be finalized
 *   and have no open cursors. The live handle is invalid afterwards; any later
 *   use of it rejects with `AUDIO_BUFFER_INVALIDATED`. For several runs,
 *   convert once, then use {@link createOfflineAudioBufferFromOffline} to copy.
 * - `mode: "windowSnapshot"`: **copies** the current ring window; the live
 *   buffer stays valid.
 * - `targetSampleRateHz`: omit/`0` keeps the live rate; `> 0` forces that rate
 *   via the native band-limited resampler. The result is a resampled copy, and
 *   whether the live handle is invalidated follows `mode` as above.
 *
 * Rate-changing transfers are not supported — use this API instead of
 * {@link transferOfflineAudioBufferFromLive} when resampling.
 * A move builds the offline buffer first and invalidates the live buffer only
 * once it exists, so a rejected call leaves the live buffer valid. A recording
 * with fewer frames than one at the new rate gives an empty buffer.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed live id, unknown `mode`, a negative or non-finite `targetSampleRateHz`, or a rate change of a multi-channel buffer.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — the live buffer was released.
 * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — the live buffer was moved by an earlier `fullIfSpooled` conversion or transfer.
 * @throws {Error} `AUDIO_TRANSFER_INVALID_STATE` — `fullIfSpooled` on a live buffer that is not finalized.
 * @throws {Error} `AUDIO_TRANSFER_CURSORS_ACTIVE` — `fullIfSpooled` while consumers still hold cursors on the live buffer.
 * @throws {Error} `AUDIO_TRANSFER_SPOOL_UNAVAILABLE` — `fullIfSpooled` and the spool file is missing or unreadable.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native create failed.
 */
export async function createOfflineAudioBufferFromLive(
  liveBufferId: LiveAudioBufferIdSource,
  options?: OfflineFromLiveOptions
): Promise<OfflineAudioBufferRef> {
  const id = resolveLiveAudioBufferId(liveBufferId);
  assertTargetSampleRateHz(options?.targetSampleRateHz);
  const result = await getNative().createOfflineAudioBufferFromLive(id, {
    mode: options?.mode,
    targetSampleRateHz: options?.targetSampleRateHz,
  });
  const info = result as unknown as OfflineAudioBufferInfo;
  return { info, bufferId: info.bufferId as OfflineBufferHandle };
}

/**
 * Create a new offline audio buffer from an existing offline buffer.
 *
 * The source buffer stays valid and independent. `targetSampleRateHz` omit/`0`
 * copies at the source rate; `> 0` forces that rate (native band-limited
 * resample with FFmpeg, linear without; mono only). `fromUs` / `toUs` copy only
 * that part of the source (µs), read in place.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed offline id, invalid target rate, or
 *   `fromUs` / `toUs` empty / outside the source.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — source buffer was released.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native create failed.
 */
export async function createOfflineAudioBufferFromOffline(
  offlineBufferId: OfflineAudioBufferIdSource,
  options?: OfflineFromOfflineOptions
): Promise<OfflineAudioBufferRef> {
  const id = resolveOfflineAudioBufferId(offlineBufferId);
  assertTargetSampleRateHz(options?.targetSampleRateHz);
  const fromUs = options?.fromUs;
  const toUs = options?.toUs;
  if (
    fromUs !== undefined &&
    (typeof fromUs !== 'number' || !Number.isFinite(fromUs) || fromUs < 0)
  ) {
    throw sdkError(
      PipelineAudioErrorCode.INVALID_ARGUMENT,
      'fromUs must be a finite number >= 0'
    );
  }
  if (
    toUs !== undefined &&
    (typeof toUs !== 'number' ||
      !Number.isFinite(toUs) ||
      toUs <= (fromUs ?? 0))
  ) {
    throw sdkError(
      PipelineAudioErrorCode.INVALID_ARGUMENT,
      'toUs must be a finite number > fromUs'
    );
  }
  const result = await getNative().createOfflineAudioBufferFromOffline(id, {
    targetSampleRateHz: options?.targetSampleRateHz,
    fromUs,
    toUs,
  });
  const info = result as unknown as OfflineAudioBufferInfo;
  return { info, bufferId: info.bufferId as OfflineBufferHandle };
}

/**
 * Create a new offline audio buffer holding `mix - gain * part`, sample by sample.
 *
 * Typical use: everything except an isolated voice is the original mix minus the
 * extracted voice. Both sources must have the same sample rate and channel count;
 * the shorter one counts as silence past its end, so the result has the length of
 * the longer one. Values are not clamped. Both sources stay valid.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed buffer id or `gain` not a finite number.
 * @throws {Error} `AUDIO_BUFFER_KIND_MISMATCH` — a source is a live buffer.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — a source buffer was released.
 * @throws {Error} `AUDIO_SAMPLE_RATE_MISMATCH` — the sources have different sample rates.
 * @throws {Error} `AUDIO_CHANNEL_COUNT_MISMATCH` — the sources have different channel counts.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native create failed.
 */
export async function createOfflineAudioBufferFromDifference(
  mix: OfflineAudioBufferIdSource,
  part: OfflineAudioBufferIdSource,
  options?: OfflineFromDifferenceOptions
): Promise<OfflineAudioBufferRef> {
  const mixId = resolveOfflineAudioBufferId(mix);
  const partId = resolveOfflineAudioBufferId(part);
  for (const id of [mixId, partId]) {
    if (!id.startsWith('off_')) {
      throw sdkError(
        PipelineAudioErrorCode.BUFFER_KIND_MISMATCH,
        `createOfflineAudioBufferFromDifference requires offline buffers; received "${id}".`
      );
    }
  }
  const gain = options?.gain ?? 1;
  if (typeof gain !== 'number' || !Number.isFinite(gain)) {
    throw sdkError(
      PipelineAudioErrorCode.INVALID_ARGUMENT,
      `gain must be a finite number`
    );
  }
  const result = await getNative().createOfflineAudioBufferFromDifference(
    mixId,
    partId,
    { gain }
  );
  const info = result as unknown as OfflineAudioBufferInfo;
  return { info, bufferId: info.bufferId as OfflineBufferHandle };
}

/**
 * Transfer ownership of a finalized live recording into a new offline buffer.
 *
 * On success, the source live buffer becomes invalidated and must no longer be used;
 * on failure it stays valid. A spool is read in place (a large one is adopted as the
 * offline buffer's file), a caller's `retention: { mode: 'path' }` file is kept. Only a
 * live buffer created with `retention: 'none'` has no spool: its ring is copied.
 * This path always preserves the live sample rate — use
 * {@link createOfflineAudioBufferFromLive} with `targetSampleRateHz` to resample.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed live id or unsupported `mode`.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — the live buffer was released.
 * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — the live buffer was already moved.
 * @throws {Error} `AUDIO_TRANSFER_INVALID_STATE` — live buffer is not finalized.
 * @throws {Error} `AUDIO_TRANSFER_SPOOL_UNAVAILABLE` — the spool file is missing or unreadable.
 * @throws {Error} `AUDIO_TRANSFER_CURSORS_ACTIVE` — consumers still hold cursors on the live buffer.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native transfer failed.
 */
export async function transferOfflineAudioBufferFromLive(
  liveBufferId: LiveAudioBufferIdSource,
  mode: OfflineTransferFromLiveMode = 'fullIfSpooled'
): Promise<OfflineAudioBufferRef> {
  const id = resolveLiveAudioBufferId(liveBufferId);
  const result = await getNative().transferOfflineAudioBufferFromLive(id, mode);
  const info = result as unknown as OfflineAudioBufferInfo;
  return { info, bufferId: info.bufferId as OfflineBufferHandle };
}

/**
 * Create an empty offline audio buffer as output target (e.g. for TTS synthesis).
 * The buffer starts unpopulated (numSamples=0); native synthesis fills it exactly once.
 *
 * @param sampleRate - Expected sample rate. For TTS: must match model output rate (use `tts.getSampleRate()`).
 * @param channelCount - Channel count (only 1/mono supported, default 1).
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — invalid sample rate or channel count.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native create failed.
 */
export async function createEmptyOfflineAudioBuffer(
  sampleRate: number,
  channelCount?: 1
): Promise<OfflineAudioBufferRef> {
  const result = await getNative().createEmptyOfflineAudioBuffer(
    sampleRate,
    channelCount
  );
  const info = result as unknown as OfflineAudioBufferInfo;
  return { info, bufferId: info.bufferId as OfflineBufferHandle };
}

// ==================== Live Audio Buffer ====================

/** A retention cap is a finite number of milliseconds > 0. */
function assertRetentionCap(maxMs: unknown, label: string): void {
  if (typeof maxMs !== 'number' || !Number.isFinite(maxMs) || maxMs <= 0) {
    throw sdkError(
      'AUDIO_INVALID_ARGUMENT',
      `${label} must be a finite number > 0`
    );
  }
}

/**
 * Create a live audio buffer with a rolling-window ring buffer.
 * `options.sampleRate` defaults to 16000 Hz when omitted.
 * A `maxDuration` retention (or a `path` with `trim: { maxMs }`) keeps at least the
 * newest `maxMs` in the spool and deletes older samples (see {@link LiveBufferRetention}).
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — a retention cap that is not a finite number > 0, or native rejected rate, channels, or retention.
 * @throws {Error} `AUDIO_SPOOL_UNAVAILABLE` — a spool was requested (`auto`, `session`, `maxDuration` or `path`) and its file cannot be opened (bad path, full disk).
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native create failed.
 */
export async function createEmptyLiveAudioBuffer(
  options: CreateEmptyLiveAudioBufferOptions
): Promise<LiveAudioBufferRef> {
  return createLiveAudioBuffer(options, false);
}

/**
 * Same as {@link createEmptyLiveAudioBuffer}, but a `{ mode: 'path' }` spool is a file the
 * SDK owns: release deletes it, and a move into an offline buffer adopts and later deletes
 * it. For the SDK's own accumulators (orchestration, ranges); not part of the public API.
 * @internal
 */
export async function createSdkSpoolLiveAudioBuffer(
  options: CreateEmptyLiveAudioBufferOptions
): Promise<LiveAudioBufferRef> {
  return createLiveAudioBuffer(options, true);
}

async function createLiveAudioBuffer(
  options: CreateEmptyLiveAudioBufferOptions,
  temporarySpool: boolean
): Promise<LiveAudioBufferRef> {
  const {
    onFramesAppended,
    onSegment,
    onError,
    onMicInputChanged,
    onMicPaused,
    onMicResumed,
    onMicInterruptionEnded,
    streamEvents,
    retention,
  } = options;

  const fr = streamEvents?.framesAppended;
  const nativeEmitAppendedEvents =
    fr !== undefined ? fr.enabled === true : Boolean(onFramesAppended);
  const appendEventMinIntervalMs =
    fr !== undefined
      ? typeof fr.minIntervalMs === 'number' &&
        Number.isFinite(fr.minIntervalMs)
        ? Math.max(0, Math.trunc(fr.minIntervalMs))
        : 0
      : 0;

  // Parse retention union into flat native args
  let retentionMode: string | undefined;
  let retentionMs: number | undefined;
  let retentionPath: string | undefined;
  let retentionTrim: string | undefined;
  let retentionTrimMaxMs: number | undefined;

  if (retention === undefined || retention === 'auto') {
    retentionMode = 'auto';
  } else if (retention === 'session') {
    retentionMode = 'session';
  } else if (retention === 'none') {
    retentionMode = 'none';
  } else if (
    typeof retention === 'object' &&
    retention.mode === 'maxDuration'
  ) {
    assertRetentionCap(retention.maxMs, 'retention.maxMs');
    retentionMode = 'maxDuration';
    retentionMs = retention.maxMs;
    retentionPath = retention.path;
  } else if (typeof retention === 'object' && retention.mode === 'path') {
    retentionMode = 'path';
    retentionPath = retention.path;
    if (retention.trim === 'auto' || retention.trim === 'session') {
      retentionTrim = retention.trim;
    } else if (
      typeof retention.trim === 'object' &&
      'maxMs' in retention.trim
    ) {
      assertRetentionCap(retention.trim.maxMs, 'retention.trim.maxMs');
      retentionTrim = 'maxDuration';
      retentionTrimMaxMs = retention.trim.maxMs;
    }
  }

  const result = await getNative().createEmptyLiveAudioBuffer({
    sampleRate: options.sampleRate ?? DEFAULT_PIPELINE_SAMPLE_RATE_HZ,
    channelCount: options.channelCount,
    ringMs: options.ringMs,
    retentionMode,
    retentionMs,
    retentionPath,
    retentionTrim,
    retentionTrimMaxMs,
    ...(temporarySpool && retentionMode === 'path'
      ? { retentionTemporary: true }
      : {}),
    emitAppendedEvents: nativeEmitAppendedEvents,
    appendEventMinIntervalMs,
  });

  const info = result as unknown as LiveAudioBufferInfo;

  const segmentationMode = normalizeSegmentationMode(
    options.segmentation?.mode,
    'off'
  );
  registerLiveAudioSegmentation(info.bufferId, segmentationMode);

  if (segmentationMode === 'auto') {
    try {
      const attached = await getNative().attachSegmentationEngine(
        info.bufferId,
        'speech',
        options.segmentation?.policy ?? DEFAULT_SPEECH_SEGMENTATION_POLICY
      );
      registerAttachedSegmentationEngine(
        info.bufferId,
        attached.engineId,
        'speech',
        {
          associatedSegmentBufferId:
            typeof attached.segmentBufferId === 'string'
              ? attached.segmentBufferId
              : undefined,
        }
      );
      if (typeof attached.segmentBufferId === 'string') {
        setAssociatedAudioSegmentBuffer(
          info.bufferId,
          attached.segmentBufferId
        );
      }
    } catch (error) {
      await getNative()
        .releasePipelineAudioBuffer(info.bufferId)
        .catch(() => {
          // Best-effort cleanup if native engine attachment fails.
        });
      throw error;
    }
  }

  const unsubscribeEvents =
    onFramesAppended ||
    onSegment ||
    onError ||
    onMicInputChanged ||
    onMicPaused ||
    onMicResumed ||
    onMicInterruptionEnded
      ? subscribeLiveAudioBufferEvents(info.bufferId, {
          onMicInputChanged,
          onMicPaused,
          onMicResumed,
          onMicInterruptionEnded,
          onFramesAppended,
          onSegment,
          onError,
        })
      : () => {};

  return {
    info,
    bufferId: info.bufferId as LiveBufferHandleRecording,
    unsubscribeEvents,
  };
}

/**
 * Append Float32 samples to a live audio buffer (recording state only).
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed live id, or JSI rejected samples/rate.
 * @throws {Error} `AUDIO_JSI_NOT_INSTALLED` — JSI bindings are not available.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — live buffer was released.
 * @throws {Error} `AUDIO_INVALID_STATE` — buffer is not recording.
 */
export function appendSamplesToLiveAudioBuffer(
  liveBufferId: LiveAudioBufferRecordingSource,
  samples: Float32Array,
  sampleRate: number
): void {
  const jsi = requireJsi();
  const id = resolveLiveAudioBufferId(liveBufferId);
  jsi.appendSamplesToLive(id, getFloat32ArrayBuffer(samples), sampleRate);
}

/**
 * Append all samples from an offline buffer to a live buffer.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed live or offline id.
 * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — live buffer was already transferred.
 * @throws {Error} `AUDIO_ALREADY_FINALIZED` — live buffer is finished.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native append failed.
 */
export async function appendOfflineToLiveAudioBuffer(
  liveBufferId: LiveAudioBufferRecordingSource,
  offlineBufferId: OfflineAudioBufferIdSource
): Promise<void> {
  await getNative().appendOfflineToLiveAudioBuffer(
    resolveLiveAudioBufferId(liveBufferId),
    resolveOfflineAudioBufferId(offlineBufferId)
  );
}

/**
 * Finalize a live audio buffer (recording → finished).
 * Returns the finished handle plus fresh `info` from native (authoritative duration, etc.).
 * No more appends allowed after this.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed live id.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — buffer was already transferred.
 * @throws {Error} `AUDIO_INVALID_STATE` — buffer is not recording.
 * @throws {Error} `AUDIO_BUFFER_KIND_MISMATCH` — refresh after finalize did not return a live buffer.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native finalize failed.
 */
export async function finalizeLiveAudioBuffer(
  liveBufferId: LiveAudioBufferRecordingSource
): Promise<LiveAudioBufferFinishedRef> {
  const id = resolveLiveAudioBufferId(liveBufferId);
  await commitFinalizeSegmentIfNeeded(id);
  await getNative().finalizeLiveAudioBuffer(id);
  const info = await refreshLiveAudioBufferInfo(id);
  if (__DEV__ && info.state !== 'finished') {
    console.warn(
      `[audiobuffer] finalizeLiveAudioBuffer: expected state 'finished', got '${info.state}'`
    );
  }
  return {
    bufferId: id as LiveBufferHandleFinished,
    info,
  };
}

// ==================== Info / Release ====================

/**
 * Get info for any pipeline audio buffer (offline or live).
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed buffer id.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — buffer was already transferred.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native info lookup failed.
 */
export async function getPipelineAudioBufferInfo(
  bufferId: PipelineAudioBufferIdSource
): Promise<PipelineAudioBufferInfo> {
  const id = resolvePipelineAudioBufferId(bufferId);
  const result = await getNative().getPipelineAudioBufferInfo(id);
  return result as unknown as PipelineAudioBufferInfo;
}

/**
 * Re-query native metadata for a live buffer (recording or finished).
 *
 * While `state === 'recording'`, `numSamples` reflects the ring window, not always
 * total session length — use `onFramesAppended` → `totalSamplesWritten` for live timers.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed live id.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — buffer was already transferred.
 * @throws {Error} `AUDIO_BUFFER_KIND_MISMATCH` — id is not a live buffer.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native info lookup failed.
 */
export async function refreshLiveAudioBufferInfo(
  source: LiveAudioBufferIdSource
): Promise<LiveAudioBufferInfo> {
  const info = await getPipelineAudioBufferInfo(source);
  if (info.kind !== 'livePcmBuffer') {
    throw sdkError(
      PipelineAudioErrorCode.BUFFER_KIND_MISMATCH,
      `refreshLiveAudioBufferInfo requires a live buffer`
    );
  }
  return info;
}

/**
 * Same as {@link refreshLiveAudioBufferInfo}, merged into a recording ref (handle unchanged).
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed live id.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — buffer was already transferred.
 * @throws {Error} `AUDIO_BUFFER_KIND_MISMATCH` — id is not a live buffer.
 * @throws {Error} `AUDIO_INTERNAL_ERROR` — native info lookup failed.
 */
export async function refreshLiveAudioBufferRef(
  ref: LiveAudioBufferRef
): Promise<LiveAudioBufferRef> {
  const info = await refreshLiveAudioBufferInfo(ref);
  return {
    ...ref,
    info,
    bufferId: ref.bufferId,
  };
}

/**
 * Release any pipeline audio buffer (offline or live).
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed buffer id.
 */
export async function releasePipelineAudioBuffer(
  bufferId: PipelineAudioBufferIdSource
): Promise<void> {
  const id = resolvePipelineAudioBufferId(bufferId);
  releaseSegmentationStateForBuffer(id);
  await getNative().releasePipelineAudioBuffer(id);
  clearLiveAudioBufferCallbacks(id);
}

// ==================== Samples Slice (debug/export) ====================

/**
 * Get a slice of Float32 samples from an offline buffer (RAM or file-backed).
 *
 * The range counts **frames**: `startFrame` is the first frame and `frameCount` the number of
 * frames wanted. A frame holds one sample per channel (interleaved), so the result has
 * `frameCount * channelCount` floats; near the end of the buffer it is shorter, past the end empty.
 * For a mono buffer, frames and samples are the same numbers.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed offline id or invalid slice range.
 * @throws {Error} `AUDIO_JSI_NOT_INSTALLED` — JSI bindings are not available.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `AUDIO_INVALID_STATE` — buffer cannot be sliced.
 */
export function getOfflineAudioBufferSamplesSlice(
  offlineBufferId: OfflineAudioBufferIdSource,
  startFrame: number,
  frameCount: number
): Float32Array {
  const jsi = requireJsi();
  const id = resolveOfflineAudioBufferId(offlineBufferId);
  const buffer = jsi.getOfflineBufferSamples(id, startFrame, frameCount);
  return new Float32Array(buffer);
}

/**
 * Copy samples of an offline buffer into an existing `Float32Array`, without
 * allocating: fills `dest` from index 0 with whole frames starting at
 * `startFrame` (a frame is `channelCount` interleaved floats, so `dest` takes up
 * to `dest.length / channelCount` frames), and returns how many frames were
 * copied (fewer near the end of the buffer; the rest of `dest` is left as it
 * was).
 *
 * Prefer this over {@link getOfflineAudioBufferSamplesSlice} in loops (e.g.
 * rendering windows): reusing one array keeps memory flat, while every slice is
 * a new native-backed array that lives until the JS garbage collector runs.
 * Pass a `subarray()` to fill only part of a larger array.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed offline id, `dest` not a `Float32Array`, or negative / non-integer `startFrame`.
 * @throws {Error} `AUDIO_JSI_NOT_INSTALLED` — JSI bindings are not available.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `AUDIO_INVALID_STATE` — buffer cannot be read.
 */
export function copyOfflineAudioBufferSamplesInto(
  offlineBufferId: OfflineAudioBufferIdSource,
  startFrame: number,
  dest: Float32Array
): number {
  if (!(dest instanceof Float32Array)) {
    throw sdkError(
      PipelineAudioErrorCode.INVALID_ARGUMENT,
      `copyOfflineAudioBufferSamplesInto needs a Float32Array dest`
    );
  }
  if (!Number.isInteger(startFrame) || startFrame < 0) {
    throw sdkError(
      PipelineAudioErrorCode.INVALID_ARGUMENT,
      `startFrame must be an integer >= 0`
    );
  }
  const id = resolveOfflineAudioBufferId(offlineBufferId);
  if (dest.length === 0) {
    return 0;
  }
  const jsi = requireJsi();
  return jsi.copyOfflineBufferSamplesInto(
    id,
    startFrame,
    dest.buffer as ArrayBuffer,
    dest.byteOffset,
    dest.length
  );
}

/**
 * Get a slice of Float32 samples from a live buffer's ring.
 * Useful for debug visualization or export.
 *
 * Live buffers are mono, so a frame is one sample: `startFrame` is counted from the oldest sample
 * the ring still holds and the result has at most `frameCount` floats.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed live id or invalid slice range.
 * @throws {Error} `AUDIO_JSI_NOT_INSTALLED` — JSI bindings are not available.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — buffer was released.
 * @throws {Error} `AUDIO_INVALID_STATE` — buffer cannot be sliced.
 */
export function getLiveAudioBufferSamplesSlice(
  liveBufferId: LiveAudioBufferIdSource,
  startFrame: number,
  frameCount: number
): Float32Array {
  const jsi = requireJsi();
  const id = resolveLiveAudioBufferId(liveBufferId);
  const buffer = jsi.getLiveBufferSamples(id, startFrame, frameCount);
  return new Float32Array(buffer);
}

/**
 * Install JSI bindings manually as fallback.
 * Usually not needed because native auto-installs during module setup.
 */
export function installJsi(): boolean {
  if (isJsiAvailable()) {
    return true;
  }
  return installJSIBindings();
}

// ==================== Mic Capture ====================

/**
 * Start microphone capture directly into a live audio buffer (no JS roundtrip).
 * Mic audio is resampled and written directly into the live buffer's ring.
 * Append events follow the buffer's `streamEvents.framesAppended` (set at create).
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed live id.
 * @throws {Error} `AUDIO_CAPTURE_FAILED` — microphone start failed.
 */
export async function startMicToLiveAudioBuffer(
  liveBufferId: LiveAudioBufferRecordingSource
): Promise<void> {
  const id = resolveLiveAudioBufferId(liveBufferId);
  await getNative().startMicToLiveAudioBuffer(id);
}

/**
 * Pause the running mic capture. Nothing is appended and no live results arrive while paused;
 * the buffer, spool, timeline and live session stay the same, so {@link resumeMicToLiveAudioBuffer}
 * continues one recording. `onMicPaused` reports reason `user`.
 * @throws {Error} `AUDIO_INVALID_STATE` — no capture is running.
 */
export async function pauseMicToLiveAudioBuffer(): Promise<void> {
  await getNative().pauseMicToLiveAudioBuffer();
}

/**
 * Resume a paused mic capture in the same buffer, whatever the pause reason (`user`,
 * `interruption`, `input_lost`). The SDK never resumes by itself: after `onMicPaused` (and
 * `onMicInterruptionEnded`, whose `shouldResume` is the system hint) the app decides, or stops
 * and finalizes as usual.
 * @throws {Error} `AUDIO_INVALID_STATE` — no capture exists.
 * @throws {Error} `AUDIO_CAPTURE_FAILED` — the microphone cannot be taken back yet; the capture stays paused.
 */
export async function resumeMicToLiveAudioBuffer(): Promise<void> {
  await getNative().resumeMicToLiveAudioBuffer();
}

/** State of the mic capture: `idle`, `recording` or `paused` with its reason. */
export async function getMicCaptureState(): Promise<MicCaptureState> {
  const raw =
    (await getNative().getMicCaptureState()) as Partial<MicCaptureState>;
  const state =
    raw.state === 'recording' || raw.state === 'paused' ? raw.state : 'idle';
  const reason = raw.pauseReason;
  return {
    state,
    pauseReason:
      state === 'paused' &&
      (reason === 'user' ||
        reason === 'interruption' ||
        reason === 'input_lost')
        ? reason
        : null,
    liveBufferId:
      typeof raw.liveBufferId === 'string' ? raw.liveBufferId : null,
  };
}

/**
 * Stop microphone capture to a live audio buffer.
 * @throws {Error} `AUDIO_CAPTURE_FAILED` — microphone stop failed.
 */
export async function stopMicToLiveAudioBuffer(): Promise<void> {
  await getNative().stopMicToLiveAudioBuffer();
}

// ==================== File Ingest to Live Buffer ====================

/**
 * Decode an audio file and stream its PCM chunks into an existing live buffer.
 *
 * The live buffer must be in `recording` state. Chunks are appended as they
 * are decoded — downstream pipeline consumers (STT, enhancement) can start
 * processing before the file is fully decoded.
 *
 * Spool is automatically enabled for the duration of file ingest to prevent
 * data loss (ring overwrite during fast decode).
 *
 * `onFramesAppended` fires per decoded chunk with
 * `appendKind: 'ingress'` and `ingressSource: 'file_ingest'`.
 *
 * @param liveBuffer - Live buffer in recording state.
 * @param source - Any FileSource: fs, app, contentUri, securityScoped, pad.
 * @param options - Decode + ingest options.
 * targetSampleRateHz semantics are the same as `createOfflineAudioBufferFromFile`:
 * omitted -> 16000, 0 -> keep source, >0 -> force explicit target.
 * @returns Handle to monitor/cancel the ingest operation.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — malformed live id, or `forceMono: false` (live buffers are mono-only; ingest always downmixes).
 * @throws {Error} `DECODE_CANCELLED` — `signal` already aborted.
 * @throws {Error} `AUDIO_BUFFER_NOT_FOUND` — live buffer was released.
 * @throws {Error} `AUDIO_INVALID_STATE` — live buffer is not recording.
 * @throws {Error} `DECODE_INTERNAL_ERROR` — native ingest failed to start.
 */
export async function ingestFileToLiveAudioBuffer(
  liveBuffer: LiveAudioBufferRecordingSource,
  source: import('../fileio/types').FileSource,
  options?: import('./types').FileIngestOptions
): Promise<import('./types').FileIngestHandle> {
  const operationId = `ingest_${Date.now()}_${++opIdCounter}`;
  const liveBufferId = resolveLiveAudioBufferId(liveBuffer);
  const targetSampleRateHz = resolveTargetSampleRateHz(
    options?.targetSampleRateHz,
    DEFAULT_PIPELINE_SAMPLE_RATE_HZ
  );
  const forceMono = options?.forceMono ?? true;
  if (!forceMono) {
    throw Object.assign(
      new Error(
        'ingestFileToLiveAudioBuffer: forceMono must be true. Live buffers are mono-only, so the file is always downmixed to mono.'
      ),
      { code: 'AUDIO_INVALID_ARGUMENT' }
    );
  }
  const autoFinalize = options?.autoFinalize ?? false;
  const backpressure = options?.backpressure ?? 'block';
  const allowDemuxerAutoProbe = options?.allowDemuxerAutoProbe ?? true;

  let progressSubscription: NativeSubscription | null = null;
  let abortHandler: (() => void) | null = null;
  const abortController = new AbortController();

  if (options?.onProgress) {
    const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
    const onProgress = options.onProgress;
    progressSubscription = emitter.addListener(
      'decodeProgress',
      (raw: unknown) => {
        const event = raw as DecodeProgressEvent & { operationId?: string };
        if (event.operationId === operationId) {
          onProgress({
            framesDecoded: event.framesDecoded,
            totalFramesEstimate: event.totalFramesEstimate,
            percent: event.percent,
            sourceSampleRate: event.sourceSampleRate,
            sourceChannels: event.sourceChannels,
          });
        }
      }
    );
  }

  if (options?.signal) {
    if (options.signal.aborted) {
      progressSubscription?.remove();
      throw Object.assign(new Error('Operation cancelled'), {
        code: 'DECODE_CANCELLED',
      });
    }
    abortHandler = () => {
      abortController.abort();
      getNative().cancelDecode(operationId);
    };
    options.signal.addEventListener('abort', abortHandler);
  }

  const { ingestId } = await getNative().startFileIngestToLiveBuffer(
    liveBufferId,
    source as any,
    targetSampleRateHz,
    forceMono,
    autoFinalize,
    backpressure,
    allowDemuxerAutoProbe,
    operationId
  );

  // The done promise listens for the native completion event
  const done = new Promise<import('./types').FileIngestResult>(
    (resolve, reject) => {
      const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
      const sub = emitter.addListener('decodeComplete', (raw: unknown) => {
        const event = raw as {
          operationId?: string;
          success?: boolean;
          totalFramesIngested?: number;
          sourceSampleRate?: number;
          sourceChannels?: number;
          autoFinalized?: boolean;
          error?: string;
          errorCode?: string;
        };
        if (event.operationId !== operationId) return;
        sub.remove();
        progressSubscription?.remove();
        if (abortHandler && options?.signal) {
          options.signal.removeEventListener('abort', abortHandler);
        }
        if (event.success) {
          resolve({
            totalFramesIngested: event.totalFramesIngested ?? 0,
            sourceSampleRate: event.sourceSampleRate ?? 0,
            sourceChannels: event.sourceChannels ?? 0,
            autoFinalized: event.autoFinalized ?? false,
          });
        } else {
          reject(
            Object.assign(new Error(event.error ?? 'File ingest failed'), {
              code: event.errorCode ?? 'DECODE_INTERNAL_ERROR',
            })
          );
        }
      });

      // Also listen to abort
      abortController.signal.addEventListener('abort', () => {
        sub.remove();
        progressSubscription?.remove();
        reject(
          Object.assign(new Error('Operation cancelled'), {
            code: 'DECODE_CANCELLED',
          })
        );
      });
    }
  );

  return {
    ingestId,
    liveBufferId,
    done,
    cancel: () => {
      abortController.abort();
      getNative().cancelDecode(operationId);
    },
    getStatus: () => getNative().getFileIngestStatus(ingestId),
  };
}

// ==================== Re-exports ====================

export type {
  OfflineAudioBufferInfo,
  OfflineAudioBufferRef,
  LiveAudioBufferInfo,
  LiveAudioBufferRef,
  LiveAudioBufferFinishedRef,
  PipelineAudioBufferInfo,
  OfflineAudioBufferIdSource,
  LiveAudioBufferIdSource,
  PipelineAudioBufferIdSource,
  LiveAudioBufferRecordingSource,
  OfflineBufferHandle,
  LiveBufferHandleRecording,
  LiveBufferHandleFinished,
  LiveBufferHandle,
  PipelineBufferHandle,
  PipelineBufferKind,
  OfflineBufferState,
  LiveBufferState,
  CreateEmptyLiveAudioBufferOptions,
  OfflineFromLiveMode,
  OfflineFromLiveOptions,
  OfflineFromOfflineOptions,
  OfflineFromDifferenceOptions,
  OfflineFromRangesOptions,
  OfflineAudioBufferFromRangesRef,
  AudioTimeRange,
  AudioRangeMapping,
  OfflineTransferFromLiveMode,
  LiveAudioIngressSource,
  LiveAudioPipelineWriter,
  LiveAudioAppendKind,
  LiveAudioBufferCallbacks,
  LiveAudioBufferFramesAppendedEvent,
  LiveAudioBufferSegmentEvent,
  LiveAudioBufferErrorEvent,
  LiveAudioMicInput,
  LiveAudioMicInputChangedEvent,
  LiveAudioMicPausedEvent,
  LiveAudioMicResumedEvent,
  MicCaptureState,
  MicPauseReason,
  LiveAudioMicInterruptionEndedEvent,
  AudioSegmentationMode,
  AudioSegmentationConfig,
  PipelineAudioErrorCodeValue,
  AudioDecodeOptions,
  OfflineFromSamplesOptions,
  DecodeProgressEvent,
  FileIngestHandle,
  FileIngestResult,
  FileIngestStatus,
  FileIngestOptions,
  DecodeErrorCodeValue,
} from './types';

export { PipelineAudioErrorCode, DecodeErrorCode } from './types';
export { createOfflineAudioBufferFromRanges } from './ranges';
export type { StreamEventSpec } from '../pipeline/streamEvents';
export { isJsiAvailable } from './jsi';

export type {
  StreamingPipelineCompletion,
  StreamingPipelineCompletionReason,
  StreamingPipelineStatus,
  StreamingPipelineHandle,
} from './streamingPipelineTypes';

/**
 * Resolve an audio buffer source to a native buffer ID string.
 * Accepts buffer references, info objects, handles, or raw strings.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — id is not `off_<uuid>` or `live_<uuid>`.
 */
export { resolvePipelineAudioBufferId };
