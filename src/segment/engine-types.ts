import type { FileSource } from '../fileio/types';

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
   * Execution provider of the VAD model: one provider (`'cpu'` default, `'coreml'`,
   * `'nnapi'`, `'xnnpack'` or `'<name>:<config file>'`, see
   * `react-native-sherpa-onnx/provider`). It is exactly one attempt: there is no
   * provider list here and no fallback to cpu. When it cannot create the VAD, the
   * segmentation engine fails to start with an error message (no `providerAttempts`).
   * A VAD run that fails off cpu: offline segmentation rejects with
   * `VAD_PROVIDER_FAILED`; a live engine stops its VAD evaluation and logs the error.
   */
  provider?: string;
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
