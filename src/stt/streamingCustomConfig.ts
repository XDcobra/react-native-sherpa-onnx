import type { FileSource } from '../fileio/types';
import {
  assertCustomModelConfig,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import type { StreamingSttConcreteModelType } from './streamingTypes';
import { SttErrorCode } from './types';

export type StreamingSttCustomPathKey =
  | 'encoder'
  | 'decoder'
  | 'joiner'
  | 'tokens'
  | 'bpeVocab'
  | 'model';

export interface StreamingTransducerCustomConfig {
  encoder: FileSource;
  decoder: FileSource;
  joiner: FileSource;
  tokens: FileSource;
  /** Optional BPE vocabulary for hotwords with `modelingUnit` `'bpe'` / `'cjkchar+bpe'`. */
  bpeVocab?: FileSource;
}

export interface StreamingParaformerCustomConfig {
  encoder: FileSource;
  decoder: FileSource;
  tokens: FileSource;
}

export interface StreamingSingleModelCustomConfig {
  model: FileSource;
  tokens: FileSource;
}

export type StreamingSttCustomConfigByModelType = {
  transducer: StreamingTransducerCustomConfig;
  nemo_transducer: StreamingTransducerCustomConfig;
  paraformer: StreamingParaformerCustomConfig;
  zipformer2_ctc: StreamingSingleModelCustomConfig;
  nemo_ctc: StreamingSingleModelCustomConfig;
  tone_ctc: StreamingSingleModelCustomConfig;
};

export type StreamingSttCustomConfig =
  StreamingSttCustomConfigByModelType[StreamingSttConcreteModelType];

const STREAMING_STT_CATEGORY = 'stt_streaming';

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `STT_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertStreamingSttCustomConfig(
  customConfig: Record<string, unknown>
): void {
  assertCustomModelConfig(customConfig, SttErrorCode.INVALID_ARGUMENT);
}

export async function resolveStreamingSttCustomConfigPaths(
  modelType: StreamingSttConcreteModelType,
  customConfig: StreamingSttCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: STREAMING_STT_CATEGORY,
    modelType,
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: SttErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key, mt) =>
      `Unknown customConfig key '${key}' for streaming modelType '${mt}'`,
  });
}
