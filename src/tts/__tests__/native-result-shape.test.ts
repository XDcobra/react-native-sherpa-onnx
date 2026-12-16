import {
  expectDetectShape,
  expectNativeShape,
  section,
  source,
} from '../../../test/jest/nativeResultShape';

it('keeps the tts detect fields on a hit and a miss', () => {
  expectDetectShape('tts', 'vits', 'ttsModel', true, {
    sizeTier: 'tiny',
    numSpeakers: 0,
    lexiconLanguages: [{ id: 'default', path: '/lex' }],
  });
});

it('keeps the tts init fields', () => {
  expectNativeShape('tts_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    sampleRate: 22050,
    numSpeakers: 0,
    acceptsText: false,
    detectedModels: [{ type: 'vits', modelDir: '/m' }],
  });
});

it('keeps generated audio and instance facts private to the worker', () => {
  expectNativeShape('tts_info', {
    acceptsText: true,
    modelType: 'vits',
    sampleRate: 22050,
    numSpeakers: 0,
  });
  expectNativeShape('tts_generated', {
    sampleRate: 22050,
    samples: [0.5, 0, -0.25],
  });
  expectNativeShape('tts_empty', {
    success: false,
    errorCode: 'TTS_EMPTY_OUTPUT',
    error: 'TTS generated empty audio',
  });
  expectNativeShape('tts_cancelled', {
    success: false,
    errorCode: 'TTS_CANCELLED',
    error: 'TTS synthesis was cancelled',
  });
});

it('uses packed audio internally and resolves synthesis without a map', () => {
  const jni = source('android/src/main/cpp/jni/tts/sherpa-onnx-tts-jni.cpp');
  expect(jni).toContain('BuildTtsInfoJsValue(');
  expect(jni).toContain('BuildTtsGeneratedJsValue(');
  expect(jni).not.toMatch(/AudioResultToMap\(|NewHashMap\(|PutFloatArray\(/);
  const batch = section(
    'android/src/main/java/com/sherpaonnx/tts/service/TtsBatchGenerationService.kt',
    'val raw = TtsNative.nativeGenerate(',
    'private fun rejectGenerateError('
  );
  expect(batch).toContain('promise.resolve(null)');
  expect(batch).not.toMatch(/Arguments\.createMap|ToWritable\(/);
  expect(source('ios/tts/bridge/SherpaOnnx+TTSBatch.mm')).toContain(
    'resolve([NSNull null])'
  );
});
