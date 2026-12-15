import type { Spec } from '../../NativeSherpaOnnx';
import {
  expectDetectShape,
  expectNativeShape,
  expectSharedResult,
  section,
} from '../../../test/jest/nativeResultShape';

it('keeps Android and iOS init models and ordered provider attempts', () => {
  expectNativeShape('punct_offline', {
    success: true,
    modelType: 'ct_transformer',
    detectedModels: [],
    executionProvider: 'cpu',
    providerAttempts: [],
  } satisfies Awaited<ReturnType<Spec['initializePunctuation']>>);
  expectNativeShape('punct_online', {
    success: true,
    modelType: 'cnn_bilstm',
    detectedModels: [{ type: 'cnn_bilstm', modelDir: '/models' }],
    executionProvider: 'cpu',
    providerAttempts: [
      {
        provider: 'coreml',
        outcome: 'unavailable',
        reason: 'platform',
        message: 'unsupported',
        durationMs: 2,
      },
      { provider: 'cpu', outcome: 'created', durationMs: 3 },
    ],
  } satisfies Awaited<ReturnType<Spec['initializeStreamingPunctuation']>>);
});

it.each(['Offline', 'Online'])('uses the shared %s init builder', (mode) => {
  const online = mode === 'Online';
  const method = online
    ? 'initializeStreamingPunctuation'
    : 'initializePunctuation';
  const next = online
    ? 'processStreamingPunctuationChunk'
    : 'punctuateOfflineTextBuffers';
  expectSharedResult(
    section(
      'android/src/main/java/com/sherpaonnx/punctuation/facade/SherpaOnnx' +
        (online ? 'Online' : '') +
        'PunctuationHelper.kt',
      'fun ' + method + '(',
      'fun ' + next + '('
    ),
    section(
      'ios/punctuation/bridge/SherpaOnnx+' + mode + 'Punctuation.mm',
      '- (void)' + method + ':',
      '- (void)' + next + ':'
    ),
    section(
      'android/src/main/cpp/jni/punctuation/sherpa-onnx-punctuation-jni.cpp',
      'jobject InitializeEngine(',
      '}\n\n'
    ),
    'BuildPunctuationInitJsValue'
  );
});

it('keeps the punctuation detect fields on a hit and a miss', () => {
  expectDetectShape('punct', 'cnn_bilstm', 'bpe_vocab', true);
});

it('reports unknown for a blank init model type', () => {
  expectNativeShape('punct_blank_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'unknown',
    detectedModels: [],
  });
});
