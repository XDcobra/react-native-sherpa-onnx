import { createEngineLifecycle } from '../engine/engineLifecycle';
import { SpeakerIdentificationErrorCode } from './types';
import SherpaOnnx from '../NativeSherpaOnnx';
import type {
  LiveAudioBufferIdSource,
  OfflineAudioBufferIdSource,
} from '../audiobuffer/types';
import { resolveOfflineRunAudioBufferId } from '../audiobuffer';
import {
  appendLiveSegment,
  createEmptyLiveSegmentBuffer,
  finalizeLiveSegmentBuffer,
  getOfflineSegmentBufferSegments,
  populateOfflineSegmentBufferIfEmpty,
  releasePipelineSegmentBuffer,
  resolveOfflineSegmentBufferId,
} from '../segmentbuffer';
import type {
  LiveSegmentBufferIdSource,
  OfflineSegmentBufferIdSource,
  SegmentMeta,
} from '../segmentbuffer/types';
import type { SpeakerEmbeddingInitializeOptions } from '../speaker-embedding/types';
import { createSpeakerEmbeddingEngine } from '../speaker-embedding/engine';
import { createSpeakerEmbeddingManager } from '../speaker-embedding/manager';
import {
  buildSpeakerEmbeddingInitBridgeOptions,
  speakerEmbeddingEngineCacheKeyFromBridgeOptions,
} from '../speaker-embedding/speakerEmbeddingNativeBridge';
import { runWithSpeakerEmbeddingCancel } from '../speaker-embedding/cancel';
import {
  isOrchestrationCancelledError,
  throwIfOrchestrationAborted,
} from '../pipeline/cancellation';
import { labelLiveSegments } from './live';
import { createSpeakerIdentificationProgressSession } from './progress';
import type {
  SpeakerIdentificationIdentifyResult,
  ImportEnrollmentsOptions,
  ImportEnrollmentsResult,
  SpeakerIdentificationLabelResult,
  SpeakerEnrollmentBundle,
  SpeakerIdentificationEngine,
  SpeakerIdentificationLabelOptions,
  SpeakerIdentificationLiveLabelOptions,
  SpeakerIdentificationSegmentOptions,
  SpeakerIdentificationIdentifyOptions,
  SpeakerIdentificationThresholdOptions,
  SpeakerIdentificationVerifyOptions,
  SpeakerIdentificationVerifyResult,
} from './types';
import { sdkError } from '../sdkError';

export type {
  SpeakerIdentificationIdentifyResult,
  ImportEnrollmentsOptions,
  ImportEnrollmentsResult,
  SpeakerIdentificationLabelResult,
  OrchestrationProgress,
  SpeakerIdentificationLabeledSegmentEvent,
  SpeakerIdentificationLiveLabeledSegmentEvent,
  SpeakerIdentificationVerifiedSegmentEvent,
  SpeakerEnrollmentBundle,
  SpeakerEnrollmentEntry,
  SpeakerIdentificationEngine,
  SpeakerIdentificationLabelOptions,
  SpeakerIdentificationLiveLabelOptions,
  SpeakerIdentificationSegmentOptions,
  SpeakerIdentificationIdentifyOptions,
  SpeakerIdentificationThresholdOptions,
  SpeakerIdentificationVerifyOptions,
  SpeakerIdentificationVerifyResult,
} from './types';

export type { SpeakerIdentificationPipelineHandle } from './streamingTypes';
export {
  OrchestrationErrorCode,
  isOrchestrationCancelledError,
} from '../pipeline/cancellation';
export type { OrchestrationCancelledError } from '../pipeline/cancellation';

// DX parity with other feature packages: detect / model types / error codes
// also live on `react-native-sherpa-onnx/speaker-embedding` (shared foundation).
export {
  detectSpeakerEmbeddingModel,
  SPEAKER_EMBEDDING_MODEL_TYPES,
  SpeakerEmbeddingErrorCode,
  assertSpeakerEmbeddingCustomConfig,
  resolveSpeakerEmbeddingCustomConfigPaths,
} from '../speaker-embedding';
export type {
  SpeakerEmbeddingCustomConfig,
  SpeakerEmbeddingCustomPathKey,
  SpeakerEmbeddingDetectModelResult,
  SpeakerEmbeddingInitializeOptions,
  SpeakerEmbeddingConcreteModelType,
  SpeakerEmbeddingModelType,
} from '../speaker-embedding';

const DEFAULT_THRESHOLD = 0.5;
const ENROLLMENT_BUNDLE_VERSION = 1 as const;

function resolveThreshold(
  options?: SpeakerIdentificationThresholdOptions
): number {
  const t = options?.threshold;
  return typeof t === 'number' && Number.isFinite(t) ? t : DEFAULT_THRESHOLD;
}

function numberArraysToEmbeddings(
  arrays: number[][],
  dim: number
): Float32Array[] {
  const out: Float32Array[] = [];
  for (let i = 0; i < arrays.length; i++) {
    const row = arrays[i]!;
    if (!Array.isArray(row) || row.length !== dim) {
      throw sdkError(
        'SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID',
        `embeddings[${i}] must be a number[] of length ${dim}`
      );
    }
    const embedding = new Float32Array(dim);
    for (let j = 0; j < dim; j++) {
      const value = row[j]!;
      if (typeof value !== 'number' || !Number.isFinite(value)) {
        throw sdkError(
          'SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID',
          `embeddings[${i}][${j}] must be a finite number`
        );
      }
      embedding[j] = value;
    }
    out.push(embedding);
  }
  return out;
}

/**
 * Enrollment identity is the embedding weights path only.
 * Engine cache keys also embed provider/numThreads — those must not block
 * reloading the same gallery after a threads/provider change.
 */
export function enrollmentModelIdentityFromKey(
  modelKey: string | undefined
): string {
  if (typeof modelKey !== 'string') {
    return '';
  }
  const trimmed = modelKey.trim();
  if (!trimmed) {
    return '';
  }
  try {
    const parsed = JSON.parse(trimmed) as { modelKey?: unknown };
    if (typeof parsed?.modelKey === 'string' && parsed.modelKey.trim()) {
      return parsed.modelKey.trim();
    }
  } catch {
    // Legacy / plain path fingerprints.
  }
  return trimmed;
}

function assertEnrollmentBundle(
  bundle: SpeakerEnrollmentBundle,
  expectedDim: number,
  expectedModelKey: string | undefined
): void {
  if (bundle == null || typeof bundle !== 'object') {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID',
      'bundle must be an object'
    );
  }
  if (bundle.version !== ENROLLMENT_BUNDLE_VERSION) {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID',
      `unsupported version ${String(
        (bundle as { version?: unknown }).version
      )} (expected ${ENROLLMENT_BUNDLE_VERSION})`
    );
  }
  if (typeof bundle.dim !== 'number' || !Number.isFinite(bundle.dim)) {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID',
      'dim must be a finite number'
    );
  }
  if (bundle.dim !== expectedDim) {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_ENROLLMENT_DIM_MISMATCH',
      `bundle dim ${bundle.dim} does not match manager dim ${expectedDim}`
    );
  }
  const bundleIdentity = enrollmentModelIdentityFromKey(bundle.modelKey);
  const expectedIdentity = enrollmentModelIdentityFromKey(expectedModelKey);
  if (
    bundleIdentity.length > 0 &&
    expectedIdentity.length > 0 &&
    bundleIdentity !== expectedIdentity
  ) {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_ENROLLMENT_MODEL_MISMATCH',
      'bundle modelKey does not match this SID instance'
    );
  }
  if (!Array.isArray(bundle.speakers)) {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID',
      'speakers must be an array'
    );
  }
}

function assertSegmentOptions(
  options?: SpeakerIdentificationSegmentOptions
): void {
  if (options?.onProgress != null && typeof options.onProgress !== 'function') {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_INVALID_OPTIONS',
      'options.onProgress must be a function'
    );
  }
}

function assertLabelOptions(options?: SpeakerIdentificationLabelOptions): void {
  assertSegmentOptions(options);
  if (options?.onLabeled != null && typeof options.onLabeled !== 'function') {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_INVALID_OPTIONS',
      'options.onLabeled must be a function'
    );
  }
}

function assertVerifyOptions(
  options?: SpeakerIdentificationVerifyOptions
): void {
  assertSegmentOptions(options);
  if (options?.onVerified != null && typeof options.onVerified !== 'function') {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_INVALID_OPTIONS',
      'options.onVerified must be a function'
    );
  }
}

function spanDurationUs(span: SegmentMeta): number {
  if (
    typeof span.durationUs === 'number' &&
    Number.isFinite(span.durationUs) &&
    span.durationUs > 0
  ) {
    return span.durationUs;
  }
  const sampleRate = span.sampleRate;
  if (sampleRate > 0) {
    return Math.round(
      ((span.endSample - span.startSample) * 1_000_000) / sampleRate
    );
  }
  return 0;
}

/** Non-empty speech spans from an offline segment buffer (skips alignment / empty ranges). */
function collectSpeechSpans(segments: SegmentMeta[]): SegmentMeta[] {
  return segments.filter(
    (seg) =>
      seg.kind === 'speech' &&
      Number.isFinite(seg.startSample) &&
      Number.isFinite(seg.endSample) &&
      seg.endSample > seg.startSample
  );
}

/**
 * Expand `string | string[]` to one trimmed name per speech span.
 * List length must match `speechSpanCount`; a single string is repeated.
 */
function resolvePerSpanSpeakerNames(
  nameOrNames: string | string[],
  speechSpanCount: number,
  apiLabel: string
): string[] {
  if (Array.isArray(nameOrNames)) {
    if (nameOrNames.length !== speechSpanCount) {
      throw sdkError(
        SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
        `${apiLabel}() name list length (${nameOrNames.length}) must match speech span count (${speechSpanCount})`
      );
    }
    const out: string[] = [];
    for (let i = 0; i < nameOrNames.length; i++) {
      const trimmed =
        typeof nameOrNames[i] === 'string' ? nameOrNames[i]!.trim() : '';
      if (trimmed.length === 0) {
        throw sdkError(
          SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
          `${apiLabel}() names[${i}] must be a non-empty string`
        );
      }
      out.push(trimmed);
    }
    return out;
  }

  const trimmed = nameOrNames.trim();
  if (trimmed.length === 0) {
    throw sdkError(
      SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
      `${apiLabel}() requires a non-empty speaker name`
    );
  }
  return Array.from({ length: speechSpanCount }, () => trimmed);
}

/**
 * Create a Speaker Identification engine on the shared embedding extractor +
 * named-speaker manager. Extractor ONNX weights are shared process-wide with
 * diarization via the C++ `SpeakerEmbeddingRunner` registry.
 * @throws {Error} `SPEAKER_EMBEDDING_INVALID_ARGUMENT` — custom model paths are incomplete or invalid.
 * @throws {Error} Native extractor init failed (`Speaker embedding initialization failed` / `SPEAKER_EMBEDDING_INIT_FAILED`).
 * @throws {Error} Native manager create failed (`Speaker embedding manager creation failed` / `SPEAKER_EMBEDDING_MANAGER_FAILED`).
 */
export async function createSpeakerIdentification(
  options: SpeakerEmbeddingInitializeOptions
): Promise<SpeakerIdentificationEngine> {
  const bridgeOptions = await buildSpeakerEmbeddingInitBridgeOptions(options);
  const modelKey =
    speakerEmbeddingEngineCacheKeyFromBridgeOptions(bridgeOptions);
  const engine = await createSpeakerEmbeddingEngine(options);
  const manager = await createSpeakerEmbeddingManager(engine.dim);

  const lifecycle = createEngineLifecycle({
    destroyedCode: SpeakerIdentificationErrorCode.DESTROYED,
    instanceId: engine.instanceId,
    label: 'Speaker identification instance',
  });
  const guard = lifecycle.guard;

  return {
    get instanceId() {
      return engine.instanceId;
    },
    get managerId() {
      return manager.managerId;
    },
    get dim() {
      return engine.dim;
    },
    get executionProvider() {
      return engine.executionProvider;
    },
    get providerAttempts() {
      return engine.providerAttempts;
    },
    async enroll(
      name: string,
      audio: OfflineAudioBufferIdSource | OfflineAudioBufferIdSource[]
    ): Promise<void> {
      guard();
      const trimmed = name.trim();
      if (trimmed.length === 0) {
        throw sdkError(
          SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
          'enroll() requires a non-empty speaker name'
        );
      }
      if (await manager.contains(trimmed)) {
        throw sdkError(
          SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
          `Speaker '${trimmed}' is already enrolled. Remove them first or choose another name.`
        );
      }
      const buffers = Array.isArray(audio) ? audio : [audio];
      if (buffers.length === 0) {
        throw sdkError(
          SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
          'enroll() requires at least one audio buffer'
        );
      }
      const audioBufferIds = buffers.map((buffer) =>
        resolveOfflineRunAudioBufferId(buffer)
      );
      const result = await SherpaOnnx.enrollSpeakerOffline(
        engine.instanceId,
        manager.managerId,
        trimmed,
        audioBufferIds,
        null,
        null
      );
      if (!result.ok) {
        throw sdkError(
          SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
          `Failed to enroll speaker '${trimmed}' (name may already exist)`
        );
      }
    },
    async enrollOfflineSegments(
      nameOrNames: string | string[],
      audioIn: OfflineAudioBufferIdSource,
      segmentsIn: OfflineSegmentBufferIdSource,
      segmentOptions?: SpeakerIdentificationSegmentOptions
    ): Promise<void> {
      guard();
      assertSegmentOptions(segmentOptions);
      const signal = segmentOptions?.signal;
      const audioBufferId = resolveOfflineRunAudioBufferId(audioIn);
      resolveOfflineSegmentBufferId(segmentsIn);
      throwIfOrchestrationAborted(signal);
      const spans = collectSpeechSpans(
        await getOfflineSegmentBufferSegments(segmentsIn)
      );
      if (spans.length === 0) {
        throw sdkError(
          SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
          'enrollOfflineSegments() requires at least one non-empty speech span'
        );
      }

      const trimmedPerSpan = resolvePerSpanSpeakerNames(
        nameOrNames,
        spans.length,
        'enrollOfflineSegments'
      );

      const uniqueNames = [...new Set(trimmedPerSpan)];
      for (const uniqueName of uniqueNames) {
        if (await manager.contains(uniqueName)) {
          throw sdkError(
            SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
            `Speaker '${uniqueName}' is already enrolled. Remove them first or choose another name.`
          );
        }
      }

      const progressSession = createSpeakerIdentificationProgressSession(
        segmentOptions?.onProgress
      );
      const byName = new Map<
        string,
        { startSamples: number[]; endSamples: number[] }
      >();
      for (let i = 0; i < spans.length; i++) {
        throwIfOrchestrationAborted(signal);
        const span = spans[i]!;
        const speakerName = trimmedPerSpan[i]!;
        progressSession.emitStep(i, spans.length, spanDurationUs(span));
        const bucket = byName.get(speakerName);
        if (bucket) {
          bucket.startSamples.push(span.startSample);
          bucket.endSamples.push(span.endSample);
        } else {
          byName.set(speakerName, {
            startSamples: [span.startSample],
            endSamples: [span.endSample],
          });
        }
      }

      // Speakers added by this call; removed again when the call is cancelled.
      const enrolledNames: string[] = [];
      try {
        for (const [speakerName, ranges] of byName) {
          throwIfOrchestrationAborted(signal);
          const audioBufferIds = ranges.startSamples.map(() => audioBufferId);
          const result = await SherpaOnnx.enrollSpeakerOffline(
            engine.instanceId,
            manager.managerId,
            speakerName,
            audioBufferIds,
            ranges.startSamples,
            ranges.endSamples
          );
          if (!result.ok) {
            throw sdkError(
              SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
              `Failed to enroll speaker '${speakerName}' (name may already exist)`
            );
          }
          enrolledNames.push(speakerName);
        }
      } catch (err) {
        if (isOrchestrationCancelledError(err)) {
          for (const enrolledName of enrolledNames) {
            await manager.remove(enrolledName).catch(() => false);
          }
        }
        throw err;
      }
    },
    async identify(
      audio: OfflineAudioBufferIdSource,
      thresholdOptions?: SpeakerIdentificationIdentifyOptions
    ): Promise<SpeakerIdentificationIdentifyResult> {
      guard();
      const bufferId = resolveOfflineRunAudioBufferId(audio);
      const threshold = resolveThreshold(thresholdOptions);
      const signal = thresholdOptions?.signal;
      const result =
        signal == null
          ? await SherpaOnnx.identifySpeakerOffline(
              engine.instanceId,
              manager.managerId,
              bufferId,
              threshold,
              null,
              null,
              null
            )
          : await runWithSpeakerEmbeddingCancel(
              engine.instanceId,
              signal,
              (operationId) =>
                SherpaOnnx.identifySpeakerOffline(
                  engine.instanceId,
                  manager.managerId,
                  bufferId,
                  threshold,
                  null,
                  null,
                  operationId
                )
            );
      const trimmed = result.name.trim();
      return { name: trimmed.length > 0 ? trimmed : null };
    },
    async search(
      embedding: Float32Array,
      thresholdOptions?: SpeakerIdentificationThresholdOptions
    ): Promise<string | null> {
      guard();
      if (!(embedding instanceof Float32Array) || embedding.length === 0) {
        throw sdkError(
          SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
          'search() requires a non-empty Float32Array embedding'
        );
      }
      if (embedding.length !== manager.dim) {
        throw sdkError(
          SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
          `search() embedding length ${embedding.length} does not match manager dim ${manager.dim}`
        );
      }
      const name = await manager.search(
        embedding,
        resolveThreshold(thresholdOptions)
      );
      const trimmed = typeof name === 'string' ? name.trim() : '';
      return trimmed.length > 0 ? trimmed : null;
    },
    async labelOfflineSegments(
      audioIn: OfflineAudioBufferIdSource,
      segmentsIn: OfflineSegmentBufferIdSource,
      segmentsOut: OfflineSegmentBufferIdSource,
      segmentOptions?: SpeakerIdentificationLabelOptions
    ): Promise<SpeakerIdentificationLabelResult> {
      guard();
      assertLabelOptions(segmentOptions);
      const audioBufferId = resolveOfflineRunAudioBufferId(audioIn);
      const segmentsInId = resolveOfflineSegmentBufferId(segmentsIn);
      const segmentsOutId = resolveOfflineSegmentBufferId(segmentsOut);
      const threshold = resolveThreshold(segmentOptions);
      const signal = segmentOptions?.signal;
      throwIfOrchestrationAborted(signal);

      // Fast path: without callbacks or signal, label all spans in one native
      // call. A signal needs the per-span loop so it can stop between spans.
      const needsSpanLoop =
        typeof segmentOptions?.onProgress === 'function' ||
        typeof segmentOptions?.onLabeled === 'function' ||
        signal != null;

      if (!needsSpanLoop) {
        return await SherpaOnnx.labelSpeakerIdentificationOfflineSegments(
          engine.instanceId,
          manager.managerId,
          audioBufferId,
          segmentsInId,
          segmentsOutId,
          threshold
        );
      }

      const spans = collectSpeechSpans(
        await getOfflineSegmentBufferSegments(segmentsIn)
      );

      if (spans.length === 0) {
        return { labeledCount: 0, unknownCount: 0 };
      }
      throwIfOrchestrationAborted(signal);

      const progressSession = createSpeakerIdentificationProgressSession(
        segmentOptions?.onProgress
      );

      let labeledCount = 0;
      let unknownCount = 0;
      let stagingLiveBufferId: string | null = null;

      try {
        const staging = await createEmptyLiveSegmentBuffer({
          sourceAudioBufferId: audioBufferId,
          spooling: { mode: 'on' },
        });
        stagingLiveBufferId = staging.bufferId;

        for (let i = 0; i < spans.length; i++) {
          throwIfOrchestrationAborted(signal);
          const span = spans[i]!;
          const durationUs = spanDurationUs(span);
          progressSession.emitStep(i, spans.length, durationUs);

          const result = await SherpaOnnx.identifySpeakerOffline(
            engine.instanceId,
            manager.managerId,
            audioBufferId,
            threshold,
            span.startSample,
            span.endSample,
            null
          );
          const trimmed = result.name.trim();
          const speakerName = trimmed.length > 0 ? trimmed : null;
          if (speakerName == null) {
            unknownCount += 1;
          } else {
            labeledCount += 1;
          }

          const sampleRate = span.sampleRate;

          await appendLiveSegment(stagingLiveBufferId, {
            kind: 'speech',
            sourceAudioBufferId: audioBufferId,
            startSample: span.startSample,
            endSample: span.endSample,
            sampleRate,
            durationUs,
            ...(span.confidence != null ? { confidence: span.confidence } : {}),
            payload: { source: 'sid', speakerName },
          });

          segmentOptions?.onLabeled?.({
            segmentIndex: i,
            totalSegments: spans.length,
            startSample: span.startSample,
            endSample: span.endSample,
            sampleRate,
            durationUs,
            speakerName,
          });
        }

        await finalizeLiveSegmentBuffer(stagingLiveBufferId);
        await populateOfflineSegmentBufferIfEmpty(
          segmentsOut,
          stagingLiveBufferId
        );
      } finally {
        if (stagingLiveBufferId != null) {
          try {
            await releasePipelineSegmentBuffer(stagingLiveBufferId);
          } catch {
            // Best-effort cleanup of staging live buffer.
          }
        }
      }

      return { labeledCount, unknownCount };
    },
    async labelLiveSegments(
      audioIn: LiveAudioBufferIdSource,
      segmentsOut: LiveSegmentBufferIdSource,
      liveOptions: SpeakerIdentificationLiveLabelOptions
    ) {
      guard();
      return lifecycle.trackPipeline(
        await labelLiveSegments(
          engine,
          manager,
          audioIn,
          segmentsOut,
          liveOptions
        )
      );
    },
    async verify(
      name: string,
      audio: OfflineAudioBufferIdSource,
      thresholdOptions?: SpeakerIdentificationThresholdOptions
    ): Promise<boolean> {
      guard();
      const result = await SherpaOnnx.verifySpeakerOffline(
        engine.instanceId,
        manager.managerId,
        resolveOfflineRunAudioBufferId(audio),
        name,
        resolveThreshold(thresholdOptions),
        null,
        null
      );
      return result.ok;
    },
    async verifyOfflineSegments(
      nameOrNames: string | string[],
      audioIn: OfflineAudioBufferIdSource,
      segmentsIn: OfflineSegmentBufferIdSource,
      verifyOptions?: SpeakerIdentificationVerifyOptions
    ): Promise<SpeakerIdentificationVerifyResult> {
      guard();
      assertVerifyOptions(verifyOptions);
      const signal = verifyOptions?.signal;
      const audioBufferId = resolveOfflineRunAudioBufferId(audioIn);
      resolveOfflineSegmentBufferId(segmentsIn);
      const threshold = resolveThreshold(verifyOptions);
      throwIfOrchestrationAborted(signal);
      const spans = collectSpeechSpans(
        await getOfflineSegmentBufferSegments(segmentsIn)
      );
      if (spans.length === 0) {
        throw sdkError(
          SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
          'verifyOfflineSegments() requires at least one non-empty speech span'
        );
      }

      const expectedPerSpan = resolvePerSpanSpeakerNames(
        nameOrNames,
        spans.length,
        'verifyOfflineSegments'
      );

      const progressSession = createSpeakerIdentificationProgressSession(
        verifyOptions?.onProgress
      );
      const matches: boolean[] = [];
      let matchCount = 0;
      let mismatchCount = 0;

      for (let i = 0; i < spans.length; i++) {
        throwIfOrchestrationAborted(signal);
        const span = spans[i]!;
        const expectedName = expectedPerSpan[i]!;
        const durationUs = spanDurationUs(span);
        progressSession.emitStep(i, spans.length, durationUs);
        const result = await SherpaOnnx.verifySpeakerOffline(
          engine.instanceId,
          manager.managerId,
          audioBufferId,
          expectedName,
          threshold,
          span.startSample,
          span.endSample
        );
        const matched = result.ok;
        matches.push(matched);
        if (matched) {
          matchCount += 1;
        } else {
          mismatchCount += 1;
        }
        verifyOptions?.onVerified?.({
          segmentIndex: i,
          totalSegments: spans.length,
          startSample: span.startSample,
          endSample: span.endSample,
          sampleRate: span.sampleRate,
          durationUs,
          expectedName,
          matched,
        });
      }

      return { matchCount, mismatchCount, matches };
    },
    async removeSpeaker(name: string): Promise<boolean> {
      guard();
      return manager.remove(name.trim());
    },
    async listSpeakers(): Promise<string[]> {
      guard();
      return manager.listSpeakers();
    },
    async contains(name: string): Promise<boolean> {
      guard();
      return manager.contains(name);
    },
    async numSpeakers(): Promise<number> {
      guard();
      return manager.numSpeakers();
    },
    async exportEnrollments(): Promise<SpeakerEnrollmentBundle> {
      guard();
      const names = await manager.listSpeakers();
      const speakers: SpeakerEnrollmentBundle['speakers'] = [];
      for (const name of names) {
        const embedding = await manager.getEmbedding(name);
        if (embedding == null || embedding.length !== manager.dim) {
          throw sdkError(
            'SPEAKER_IDENTIFICATION_ENROLL_INVALID_RESULT',
            `missing embedding for speaker '${name}'`
          );
        }
        speakers.push({
          name,
          embeddings: [Array.from(embedding)],
        });
      }
      return {
        version: ENROLLMENT_BUNDLE_VERSION,
        dim: manager.dim,
        modelKey,
        speakers,
      };
    },
    async importEnrollments(
      bundle: SpeakerEnrollmentBundle,
      importOptions?: ImportEnrollmentsOptions
    ): Promise<ImportEnrollmentsResult> {
      guard();
      assertEnrollmentBundle(bundle, manager.dim, modelKey);
      const replaceExisting = importOptions?.replaceExisting === true;

      let imported = 0;
      const skipped = 0;

      for (let i = 0; i < bundle.speakers.length; i++) {
        const entry = bundle.speakers[i];
        if (entry == null || typeof entry !== 'object') {
          throw sdkError(
            'SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID',
            `speakers[${i}] must be an object`
          );
        }
        const trimmed = typeof entry.name === 'string' ? entry.name.trim() : '';
        if (trimmed.length === 0) {
          throw sdkError(
            'SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID',
            `speakers[${i}].name must be a non-empty string`
          );
        }
        if (!Array.isArray(entry.embeddings) || entry.embeddings.length === 0) {
          throw sdkError(
            'SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID',
            `speakers[${i}].embeddings must be a non-empty array`
          );
        }
        const embeddings = numberArraysToEmbeddings(
          entry.embeddings,
          manager.dim
        );

        if (replaceExisting) {
          await manager.remove(trimmed);
        }

        const ok = await manager.add(trimmed, embeddings);
        if (!ok) {
          throw sdkError(
            SpeakerIdentificationErrorCode.INVALID_ARGUMENT,
            `Failed to import speaker '${trimmed}' (name may already exist)`
          );
        }
        imported += 1;
      }

      return { imported, skipped };
    },
    destroy(): Promise<void> {
      return lifecycle.destroyOnce(async () => {
        await manager.destroy();
        await engine.destroy();
      });
    },
  };
}
export { SpeakerIdentificationErrorCode } from './types';
