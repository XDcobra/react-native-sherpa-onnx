import type { FileSource } from '../fileio/types';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import type { SpeakerEmbeddingCustomConfig } from './customConfig';
import type { QuantizationPreference } from '../download/types';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

export {
  DETECTION_SOURCES,
  isDetectionSource,
  type DetectionSource,
  type DetectedModelEntry,
  type SpeakerEmbeddingDetectModelResult,
  type ModelDetectResultBase,
} from '../types/modelDetect';

export type SpeakerEmbeddingConcreteModelType =
  | 'wespeaker'
  | '3d-speaker'
  | 'nemo';

export type SpeakerEmbeddingModelType =
  | SpeakerEmbeddingConcreteModelType
  | 'auto';

export const SPEAKER_EMBEDDING_MODEL_TYPES: readonly SpeakerEmbeddingModelType[] =
  ['wespeaker', '3d-speaker', 'nemo', 'auto'] as const;

export type SpeakerEmbeddingInitializeOptionsShared = {
  /** Inference threads (whole number, below 1 = the default). Default: 1 */
  numThreads?: number;
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  /** Native debug logging. Default: false */
  debug?: boolean;
};

export type SpeakerEmbeddingAutoInitializeOptions =
  SpeakerEmbeddingInitializeOptionsShared & {
    initMode?: 'auto';
    modelSource: FileSource;
    quantization?: QuantizationPreference;
    modelType?: SpeakerEmbeddingModelType;
  };

export type SpeakerEmbeddingCustomInitializeOptions =
  SpeakerEmbeddingInitializeOptionsShared & {
    initMode: 'custom';
    modelType: SpeakerEmbeddingConcreteModelType;
    customConfig: SpeakerEmbeddingCustomConfig;
  };

export type SpeakerEmbeddingInitializeOptions =
  | SpeakerEmbeddingAutoInitializeOptions
  | SpeakerEmbeddingCustomInitializeOptions;

export type SpeakerEmbeddingExtractRange = {
  startSample: number;
  endSample: number;
};

export type SpeakerEmbeddingExtractOptions = {
  /**
   * Stops the extraction. The call rejects with `name: 'AbortError'` and code
   * `SPEAKER_EMBEDDING_CANCELLED`. Native code stops while it waits for the
   * extractor, between one-second chunks of the audio and before the model
   * run; a model run that has already started finishes first.
   */
  signal?: AbortSignal;
};

export interface SpeakerEmbeddingEngine {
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
  readonly dim: number;
  /**
   * Extract one embedding from an offline audio buffer, optionally cropped to `range`.
   * @throws {Error} `SPEAKER_EMBEDDING_COMPUTE_FAILED` — native extract failed.
   * @throws {Error} `SPEAKER_EMBEDDING_INVALID_ARGUMENT` — range or buffer args are invalid.
   * @throws {Error} `SPEAKER_EMBEDDING_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `SPEAKER_EMBEDDING_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `SPEAKER_EMBEDDING_BUFFER_KIND_MISMATCH` — buffer is not offline audio.
   * @throws {Error} `SPEAKER_EMBEDDING_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `SPEAKER_EMBEDDING_CANCELLED` — `options.signal` aborted; `name` is `'AbortError'`.
   */
  extractFromOfflineAudio(
    audio: OfflineAudioBufferIdSource,
    range?: SpeakerEmbeddingExtractRange,
    options?: SpeakerEmbeddingExtractOptions
  ): Promise<Float32Array>;
  destroy(): Promise<void>;
}

export interface SpeakerEmbeddingManager {
  readonly managerId: string;
  readonly dim: number;
  /**
   * Enroll `name` with one or more embeddings of this manager's `dim`.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native add failed.
   */
  add(name: string, embeddings: Float32Array[]): Promise<boolean>;
  /**
   * Remove an enrolled speaker.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native remove failed.
   */
  remove(name: string): Promise<boolean>;
  /**
   * Search for the closest enrolled name above `threshold`.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native search failed.
   */
  search(embedding: Float32Array, threshold: number): Promise<string>;
  /**
   * Verify that `embedding` matches enrolled `name` above `threshold`.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native verify failed.
   */
  verify(
    name: string,
    embedding: Float32Array,
    threshold: number
  ): Promise<boolean>;
  /**
   * Whether `name` is enrolled.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native lookup failed.
   */
  contains(name: string): Promise<boolean>;
  /**
   * Number of enrolled speakers.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native count failed.
   */
  numSpeakers(): Promise<number>;
  /**
   * List enrolled speaker names.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native list failed.
   */
  listSpeakers(): Promise<string[]>;
  /**
   * Stored averaged embedding for `name`, or `null` if the name is not enrolled.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — empty name or native readout failed.
   */
  getEmbedding(name: string): Promise<Float32Array | null>;
  destroy(): Promise<void>;
}
