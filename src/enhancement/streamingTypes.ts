import type {
  EnhanceSegmentationConfig,
  EnhancementConcreteModelType,
  EnhancementInitializeOptions,
} from './types';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import type { StreamingPipelineHandle } from '../audiobuffer/streamingPipelineTypes';
import type { ExecutionProvider, ProviderAttempt } from '../provider';

export interface StreamingEnhancementEnhanceOptions {
  segmentation?: EnhanceSegmentationConfig;
}

type StreamingEnhancementEngineCore<F extends EnhancementConcreteModelType> = {
  readonly instanceId: string;
  /**
   * The provider of the attempt that created the engine, as a bare name (`'coreml'` for
   * `'coreml:<file>'`). See `ExecutionProvider`.
   */
  readonly executionProvider: ExecutionProvider;
  /**
   * Every attempt of the create call, in order (at least one); the last one created the
   * engine. See `ProviderRequest`.
   */
  readonly providerAttempts: readonly ProviderAttempt[];
  readonly modelType: F;
  getSampleRate(): Promise<number>;
  getFrameShiftInSamples(): Promise<number>;
  destroy(): Promise<void>;
  /**
   * Start an online denoise pipeline from a live input buffer into a live output buffer.
   * @throws {Error} `ENHANCEMENT_INVALID_ARGUMENT` — `inputBufferId` is not a `live_*` audio buffer.
   * @throws {Error} `ENHANCEMENT_INVALID_SEGMENTATION` — segmentation policy is invalid for online enhance.
   * @throws {Error} `ENHANCEMENT_FAILED` — native online enhance failed.
   * @throws {Error} `ENHANCEMENT_BUFFER_NOT_FOUND` — a live buffer id is empty, unknown or already released.
   * @throws {Error} `ENHANCEMENT_BUFFER_NOT_RECORDING` — the live input or output buffer is already finalized (checked before anything starts, on both platforms).
   * @throws {Error} `ENHANCEMENT_PIPELINE_ALREADY_RUNNING` — a running pipeline of this engine did not stop in time to be replaced.
   * @throws {Error} `ENHANCEMENT_BUFFER_KIND_MISMATCH` — a buffer id names a buffer of another kind (e.g. an offline audio buffer).
   * @throws {Error} `ENHANCEMENT_SAMPLE_RATE_MISMATCH` — the live input buffer's sample rate differs from the model's (both platforms).
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live buffer was moved into an offline buffer before the pipeline started or while it ran.
   * @throws {Error} `ENHANCEMENT_OUT_OF_MEMORY` — native ran out of memory; the pipeline stops and `completed` rejects with it.
   * @throws {Error} `PIPELINE_FAILED` — the pipeline could not be started. A worker that fails later rejects `completed` with its module code (`ENHANCEMENT_FAILED`, `ENHANCEMENT_OUT_OF_MEMORY`); `PIPELINE_FAILED` is its fallback only when native sends no code.
   */
  enhance(
    inputBufferId: string,
    outputBufferId: string,
    options?: StreamingEnhancementEnhanceOptions
  ): Promise<EnhancementPipelineHandle>;
};

export type StreamingEnhancementEngineOf<
  F extends EnhancementConcreteModelType
> = StreamingEnhancementEngineCore<F> &
  (F extends 'voxlock'
    ? {
        /**
         * Lock a VoxLock online engine to a specific voice from an offline PCM buffer.
         * Same contract as `EnhancementEngine.setVoiceSample`.
         * @throws {Error} `ENHANCEMENT_INVALID_ARGUMENT` — clip shorter than the model's voice sample length after resample.
         * @throws {Error} `ENHANCEMENT_OUT_OF_MEMORY` — native ran out of memory preparing the clip.
         * @throws {Error} `ENHANCEMENT_PROVIDER_FAILED` — the engine failed on a provider other than cpu.
         * @throws {Error} `ENHANCEMENT_FAILED` — the engine could not prepare the clip for another reason.
         */
        setVoiceSample(buffer: OfflineAudioBufferIdSource): Promise<void>;
      }
    : { setVoiceSample?: never });

/** A real union so `engine.modelType === 'voxlock'` narrows. */
export type StreamingEnhancementEngine = {
  [F in EnhancementConcreteModelType]: StreamingEnhancementEngineOf<F>;
}[EnhancementConcreteModelType];

export type StreamingEnhancementEngineForInit<
  O extends EnhancementInitializeOptions
> = O extends { modelType: infer T }
  ? T extends EnhancementConcreteModelType
    ? StreamingEnhancementEngineOf<T>
    : StreamingEnhancementEngine
  : StreamingEnhancementEngine;

/** Pipeline handle returned by `StreamingEnhancementEngine.enhance()` — same controls as `StreamingPipelineHandle` plus the online denoiser `instanceId`. */
export interface EnhancementPipelineHandle extends StreamingPipelineHandle {
  /** Online enhancement engine instance driving this pipeline (`startEnhancementPipeline` first arg). */
  readonly instanceId: string;
}
