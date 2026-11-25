import type {
  PunctuationCustomPathKey,
  StreamingPunctuationCustomPathKey,
} from 'react-native-sherpa-onnx/punctuation';

const OFFLINE_LABELS: Record<PunctuationCustomPathKey, string> = {
  ct_transformer: 'CT-Transformer ONNX',
};

const STREAMING_LABELS: Record<StreamingPunctuationCustomPathKey, string> = {
  cnn_bilstm: 'CNN-BiLSTM ONNX',
  bpe_vocab: 'BPE vocabulary',
};

export function labelForPunctuationCustomPathKey(
  key: PunctuationCustomPathKey
): string {
  return OFFLINE_LABELS[key] ?? key;
}

export function labelForStreamingPunctuationCustomPathKey(
  key: StreamingPunctuationCustomPathKey
): string {
  return STREAMING_LABELS[key] ?? key;
}
