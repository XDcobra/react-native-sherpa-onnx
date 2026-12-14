import type { FileSource } from '../fileio/types';
import { ModelCategory } from '../download/types';
import {
  assertCustomModelConfig,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import type { SttConcreteModelType } from './types';
import { SttErrorCode } from './types';

export type SttCustomPathKey =
  | 'encoder'
  | 'decoder'
  | 'joiner'
  | 'tokens'
  | 'bpeVocab'
  | 'paraformerModel'
  | 'ctcModel'
  | 'whisperEncoder'
  | 'whisperDecoder'
  | 'funasrEncoderAdaptor'
  | 'funasrLlm'
  | 'funasrEmbedding'
  | 'funasrTokenizer'
  | 'qwen3ConvFrontend'
  | 'qwen3Encoder'
  | 'qwen3Decoder'
  | 'qwen3Tokenizer'
  | 'cohereEncoder'
  | 'cohereDecoder'
  | 'moonshinePreprocessor'
  | 'moonshineEncoder'
  | 'moonshineUncachedDecoder'
  | 'moonshineCachedDecoder'
  | 'moonshineMergedDecoder'
  | 'fireRedEncoder'
  | 'fireRedDecoder'
  | 'canaryEncoder'
  | 'canaryDecoder'
  | 'dolphinModel'
  | 'omnilingualModel'
  | 'medasrModel'
  | 'telespeechCtcModel'
  | SttQnnCustomPathKey;

/**
 * QNN context binaries (`.bin` files of a QNN pack), by role. A model type with a QNN path takes
 * them instead of its ONNX files: `qnnModel` (sense_voice, zipformer_ctc, nemo_ctc),
 * `qnnEncoder` + `qnnPredictor` + `qnnDecoder` (paraformer), `qnnEncoder` + `qnnDecoder` +
 * `qnnJoiner` (transducer, nemo_transducer), `qnnEncoder` + `qnnDecoder` (whisper, moonshine),
 * always with `tokens`. Mixing them with the ONNX keys is `STT_INVALID_ARGUMENT`; every file must
 * exist. Such an engine is created only with the provider `qnn`.
 */
export type SttQnnCustomPathKey =
  | 'qnnModel'
  | 'qnnEncoder'
  | 'qnnPredictor'
  | 'qnnDecoder'
  | 'qnnJoiner';

type SttCustomConfigBase = Partial<Record<SttCustomPathKey, FileSource>>;

/** The QNN set of a single-model kind: `qnnModel` + `tokens`. */
export interface SttQnnSingleModelCustomConfig extends SttCustomConfigBase {
  qnnModel: FileSource;
  tokens: FileSource;
}

/** The QNN set of a paraformer: encoder, predictor and decoder context binaries + `tokens`. */
export interface SttQnnParaformerCustomConfig extends SttCustomConfigBase {
  qnnEncoder: FileSource;
  qnnPredictor: FileSource;
  qnnDecoder: FileSource;
  tokens: FileSource;
}

/** The QNN set of a transducer: encoder, decoder and joiner context binaries + `tokens`. */
export interface SttQnnTransducerCustomConfig extends SttCustomConfigBase {
  qnnEncoder: FileSource;
  qnnDecoder: FileSource;
  qnnJoiner: FileSource;
  tokens: FileSource;
}

/** The QNN set of Whisper and Moonshine: encoder and decoder context binaries + `tokens`. */
export interface SttQnnEncoderDecoderCustomConfig extends SttCustomConfigBase {
  qnnEncoder: FileSource;
  qnnDecoder: FileSource;
  tokens: FileSource;
}

export interface SttTransducerCustomConfig extends SttCustomConfigBase {
  encoder: FileSource;
  decoder: FileSource;
  joiner: FileSource;
  tokens: FileSource;
  bpeVocab?: FileSource;
}

export interface SttParaformerCustomConfig extends SttCustomConfigBase {
  tokens: FileSource;
  paraformerModel?: FileSource;
  encoder?: FileSource;
  decoder?: FileSource;
}

export interface SttCtcCustomConfig extends SttCustomConfigBase {
  ctcModel: FileSource;
  tokens: FileSource;
}

export interface SttWhisperCustomConfig extends SttCustomConfigBase {
  whisperEncoder: FileSource;
  whisperDecoder: FileSource;
  tokens: FileSource;
}

export interface SttFunAsrNanoCustomConfig extends SttCustomConfigBase {
  funasrEncoderAdaptor: FileSource;
  funasrLlm: FileSource;
  funasrEmbedding: FileSource;
  funasrTokenizer: FileSource;
}

export interface SttQwen3AsrCustomConfig extends SttCustomConfigBase {
  qwen3ConvFrontend: FileSource;
  qwen3Encoder: FileSource;
  qwen3Decoder: FileSource;
  qwen3Tokenizer: FileSource;
}

export interface SttCohereTranscribeCustomConfig extends SttCustomConfigBase {
  cohereEncoder: FileSource;
  cohereDecoder: FileSource;
  tokens: FileSource;
}

export interface SttMoonshineCustomConfig extends SttCustomConfigBase {
  moonshinePreprocessor: FileSource;
  moonshineEncoder: FileSource;
  moonshineUncachedDecoder: FileSource;
  moonshineCachedDecoder: FileSource;
  tokens: FileSource;
}

export interface SttMoonshineV2CustomConfig extends SttCustomConfigBase {
  moonshineEncoder: FileSource;
  moonshineMergedDecoder: FileSource;
}

export interface SttFireRedAsrCustomConfig extends SttCustomConfigBase {
  fireRedEncoder: FileSource;
  fireRedDecoder: FileSource;
  tokens: FileSource;
}

export interface SttCanaryCustomConfig extends SttCustomConfigBase {
  canaryEncoder: FileSource;
  canaryDecoder: FileSource;
  tokens: FileSource;
}

export interface SttSingleModelCustomConfig extends SttCustomConfigBase {
  tokens: FileSource;
  dolphinModel?: FileSource;
  omnilingualModel?: FileSource;
  medasrModel?: FileSource;
  telespeechCtcModel?: FileSource;
}

export type SttCustomConfigByModelType = {
  transducer: SttTransducerCustomConfig | SttQnnTransducerCustomConfig;
  nemo_transducer: SttTransducerCustomConfig | SttQnnTransducerCustomConfig;
  paraformer: SttParaformerCustomConfig | SttQnnParaformerCustomConfig;
  nemo_ctc: SttCtcCustomConfig | SttQnnSingleModelCustomConfig;
  wenet_ctc: SttCtcCustomConfig;
  sense_voice: SttCtcCustomConfig | SttQnnSingleModelCustomConfig;
  zipformer_ctc: SttCtcCustomConfig | SttQnnSingleModelCustomConfig;
  ctc: SttCtcCustomConfig | SttQnnSingleModelCustomConfig;
  tone_ctc: SttCtcCustomConfig;
  whisper: SttWhisperCustomConfig | SttQnnEncoderDecoderCustomConfig;
  funasr_nano: SttFunAsrNanoCustomConfig;
  qwen3_asr: SttQwen3AsrCustomConfig;
  cohere_transcribe: SttCohereTranscribeCustomConfig;
  fire_red_asr: SttFireRedAsrCustomConfig;
  moonshine: SttMoonshineCustomConfig | SttQnnEncoderDecoderCustomConfig;
  moonshine_v2: SttMoonshineV2CustomConfig;
  dolphin: SttSingleModelCustomConfig & { dolphinModel: FileSource };
  canary: SttCanaryCustomConfig;
  omnilingual: SttSingleModelCustomConfig & { omnilingualModel: FileSource };
  medasr: SttSingleModelCustomConfig & { medasrModel: FileSource };
  telespeech_ctc: SttSingleModelCustomConfig & {
    telespeechCtcModel: FileSource;
  };
};

export type SttCustomConfig = SttCustomConfigByModelType[SttConcreteModelType];

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `STT_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertSttCustomConfig(
  customConfig: Record<string, unknown>
): void {
  assertCustomModelConfig(customConfig, SttErrorCode.INVALID_ARGUMENT);
}

export async function resolveSttCustomConfigPaths(
  modelType: SttConcreteModelType,
  customConfig: SttCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: ModelCategory.Stt,
    modelType,
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: SttErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key, mt) =>
      `Unknown customConfig key '${key}' for modelType '${mt}'`,
  });
}
