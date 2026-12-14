import type { FileSource } from '../fileio/types';
import type { ProviderRequest } from '../provider';

export type SegmentationEvaluator =
  | 'text_synthetic_auto'
  | 'text_punctuation_assisted'
  | 'speech_energy_silence'
  | 'speech_vad_model'
  | 'speech_pyannote_segmentation'
  | 'continuous_frames';

export type SpeechVadModelAuto = {
  initMode?: 'auto';
  modelPath: FileSource;
};

export type SpeechVadModelCustom = {
  initMode: 'custom';
  modelType: import('../vad/types').VadConcreteModelType;
  customConfig: import('../vad/customConfig').VadCustomConfig;
};

export type SpeechVadModelConfig = SpeechVadModelAuto | SpeechVadModelCustom;

type SegmentationPolicyCommon = {
  maxLengthChars?: number;
  sentenceBoundary?: boolean;
  /**
   * When set (non-empty), replaces the built-in sentence-boundary delimiter set for
   * `text_synthetic_auto` and `text_punctuation_assisted`. Each entry is one delimiter
   * string (often one character; multi-character sequences such as `…` or `\r\n` are allowed).
   * Omit or leave unset to use SDK defaults (Latin/CJK/Arabic/Devanagari punctuation + newline).
   */
  sentenceBoundaryChars?: string[];
  languageHints?: string[];
  silenceThresholdMs?: number;
  energyThresholdDb?: number;
  minSegmentMs?: number;
  maxSegmentMs?: number;
  hangoverMs?: number;
  checkpointIntervalMs?: number;
  punctuationInstanceId?: string;
};

export type SpeechVadSegmentationPolicy = SegmentationPolicyCommon & {
  evaluator: 'speech_vad_model';
  /**
   * Execution provider of the VAD model, a `ProviderRequest` like the `provider` option of
   * `createVad` (`'cpu'` default): a string is exactly one attempt, a list is tried in order,
   * and nothing is added (no implicit cpu). See `react-native-sherpa-onnx/provider`.
   * When no attempt creates the VAD, the segmentation engine does not start and rejects with
   * `VAD_PROVIDER_FAILED` (the last attempt was not cpu; `error.userInfo` is `{ provider,
   * phase: 'init', attempts }`) or `VAD_OUT_OF_MEMORY` (`userInfo.attempts`); a failure whose
   * last attempt was cpu, or that happened before the first attempt, is
   * `SEGMENTATION_POLICY_MODEL_UNAVAILABLE` (`userInfo.attempts`, empty before the first
   * attempt). A VAD run that fails off cpu: offline segmentation rejects with
   * `VAD_PROVIDER_FAILED` (`userInfo` `{ provider, phase: 'run' }`); a live engine stops its
   * VAD evaluation and logs the error.
   */
  provider?: ProviderRequest;
  vadThreshold?: number;
  vadMinSpeechMs?: number;
  vadMinSilenceMs?: number;
} & SpeechVadModelConfig;

export type SpeechPyannoteSegmentationPolicy = SegmentationPolicyCommon & {
  evaluator: 'speech_pyannote_segmentation';
  /** Pyannote / reverb pack directory or `model.onnx` path. */
  modelPath: FileSource;
  /** Window hop as a fraction of window size (default `0.1`). */
  windowShiftRatio?: number;
  /** Drop spans shorter than this, in ms (default `300`). */
  minDurationOnMs?: number;
  /** Merge same-run gaps up to this, in ms (default `500`). */
  minDurationOffMs?: number;
};

export type NonSpeechVadSegmentationPolicy = SegmentationPolicyCommon & {
  evaluator: Exclude<
    SegmentationEvaluator,
    'speech_vad_model' | 'speech_pyannote_segmentation'
  >;
};

export type SegmentationPolicy =
  | SpeechVadSegmentationPolicy
  | SpeechPyannoteSegmentationPolicy
  | NonSpeechVadSegmentationPolicy;

export interface SegmentationConfig {
  policy?: SegmentationPolicy;
}

export const SegmentationErrorCode = {
  BUFFER_NOT_FOUND: 'SEGMENTATION_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'SEGMENTATION_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_RECORDING: 'SEGMENTATION_BUFFER_NOT_RECORDING',
  /** Offline segmentation: the offline buffer is missing or unreadable. */
  BUFFER_STATE_INVALID: 'SEGMENTATION_BUFFER_STATE_INVALID',
  ENGINE_ALREADY_ATTACHED: 'SEGMENTATION_ENGINE_ALREADY_ATTACHED',
  ENGINE_DETACHED: 'SEGMENTATION_ENGINE_DETACHED',
  POLICY_INVALID: 'SEGMENTATION_POLICY_INVALID',
  POLICY_INVALID_FOR_OFFLINE: 'SEGMENTATION_POLICY_INVALID_FOR_OFFLINE',
  POLICY_MODEL_UNAVAILABLE: 'SEGMENTATION_POLICY_MODEL_UNAVAILABLE',
  POLICY_PUNCTUATION_INSTANCE_NOT_FOUND:
    'SEGMENTATION_POLICY_PUNCTUATION_INSTANCE_NOT_FOUND',
  SAMPLE_RATE_MISMATCH: 'SEGMENTATION_SAMPLE_RATE_MISMATCH',
  CHANNEL_COUNT_MISMATCH: 'SEGMENTATION_CHANNEL_COUNT_MISMATCH',
} as const;

export type SegmentationErrorCodeValue =
  (typeof SegmentationErrorCode)[keyof typeof SegmentationErrorCode];

export interface SegmentationEngineRef {
  engineId: string;
}

export interface SegmentationEngineInfo {
  engineId: string;
  attachedBufferId: string;
  domain: 'text' | 'speech';
  policy: SegmentationPolicy;
  state: 'active' | 'detached';
  totalSegmentsCommitted: number;
  lastSegmentId?: string;
  segmentBufferId?: string;
}
