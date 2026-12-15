import type { FileSource } from '../fileio/types';
import type {
  StreamingPipelineCompletion,
  StreamingPipelineStatus,
} from '../audiobuffer/streamingPipelineTypes';
import type { LiveTextBufferIdSource } from '../textbuffer/types';
import type { SegmentationPolicy } from '../segment/engine-types';
import type { TextInputNormalization } from './textInputNormalization';
import type { QuantizationPreference } from '../download/types';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

export type StreamingPunctuationConcreteModelType = 'cnn_bilstm';

export type StreamingPunctuationModelType =
  | StreamingPunctuationConcreteModelType
  | 'auto';

export const STREAMING_PUNCTUATION_MODEL_TYPES: readonly StreamingPunctuationModelType[] =
  ['cnn_bilstm', 'auto'] as const;

export type StreamingPunctuationInitializeOptionsShared = {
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

export type StreamingPunctuationAutoInitializeOptions =
  StreamingPunctuationInitializeOptionsShared & {
    initMode?: 'auto';
    /** OnlinePunctuation layout (CNN-BiLSTM + bpe.vocab). */
    modelSource: FileSource;
    quantization?: QuantizationPreference;
    modelType?: StreamingPunctuationModelType;
  };

export type StreamingPunctuationCustomInitializeOptions =
  StreamingPunctuationInitializeOptionsShared & {
    initMode: 'custom';
    modelType: StreamingPunctuationConcreteModelType;
    customConfig: import('./customConfig').StreamingPunctuationCustomConfig;
  };

export type StreamingPunctuationInitializeOptions =
  | StreamingPunctuationAutoInitializeOptions
  | StreamingPunctuationCustomInitializeOptions;

export type StreamingPunctuationOptions = {
  /**
   * Applied to each committed input segment before `OnlinePunctuation` inference.
   * Default: `'lower'`: CNN-BiLSTM is trained on lowercase text, so ALL-CAPS ASR output degrades it.
   */
  textInputNormalization?: TextInputNormalization;
  segmentation?: {
    mode?: 'off' | 'manual' | 'auto';
    policy?: SegmentationPolicy;
  };
};

export type PunctuationPipelineHandle = {
  readonly instanceId: string;
  readonly pipelineId: string;
  readonly completed: Promise<StreamingPipelineCompletion>;
  stop(): Promise<void>;
  /**
   * Drain any remaining **input** segments through the worker (native queue).
   * Call **after** `finalizeLiveTextBuffer` on the live **input** buffer so no
   * further segments can appear; then `stop()` and `completed` as in the
   * streaming punctuation doc (`docs/punctuation-streaming.md`). Flushing only
   * the pipeline while the input is still `recording` does not replace
   * finalizing the input — you may need another `flush()` after more commits.
   */
  flush(): Promise<void>;
  reset(): Promise<void>;
  getStatus(): Promise<StreamingPipelineStatus>;
};

export type StreamingPunctuationEngine = {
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
  /**
   * Start an online punctuation pipeline from a live text buffer into a live output buffer.
   * @throws {Error} `PUNCTUATION_INVALID_ARGUMENT` — `textIn` is not a `txt_live_*` buffer.
   * @throws {Error} `SEGMENTATION_POLICY_INVALID` — segmentation policy fields are invalid.
   * @throws {Error} `PUNCTUATION_INSTANCE_NOT_FOUND` — engine was destroyed.
   * @throws {Error} `PUNCTUATION_FAILED` — native online punctuate failed.
   * @throws {Error} `PUNCTUATION_PIPELINE_FAILED` — the pipeline could not be started, or the worker failed; `completed` rejects with it.
   * @throws {Error} `PUNCTUATION_OUT_OF_MEMORY` — native ran out of memory; the pipeline stops and `completed` rejects with it.
   * @throws {Error} `PUNCTUATION_BUFFER_NOT_FOUND` — live text buffer is unknown or released.
   * @throws {Error} `PUNCTUATION_BUFFER_KIND_MISMATCH` — buffer is not the required live text kind.
   * @throws {Error} `PUNCTUATION_BUFFER_NOT_RECORDING` — live text buffer is not recording.
   * @throws {Error} `PUNCTUATION_PIPELINE_ALREADY_RUNNING` — a running pipeline of this engine did not stop in time to be replaced.
   */
  punctuate(
    textIn: LiveTextBufferIdSource,
    textOut: LiveTextBufferIdSource,
    options?: StreamingPunctuationOptions
  ): Promise<PunctuationPipelineHandle>;
  destroy(): Promise<void>;
};
