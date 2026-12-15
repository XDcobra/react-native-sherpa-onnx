import {
  expectDetectShape,
  expectNativeShape,
  section,
  source,
} from '../../../test/jest/nativeResultShape';

it('keeps the separation detect fields on a hit and a miss', () => {
  expectDetectShape('sep', 'uvr', 'model', false);
});

it('keeps the separation init fields', () => {
  expectNativeShape('sep_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    sampleRate: 44100,
    numStems: 2,
    modelType: 'uvr',
    detectedModels: [{ type: 'uvr', modelDir: '/m' }],
  });
  expectNativeShape('sep_empty_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    sampleRate: 0,
    numStems: 0,
    modelType: 'unknown',
    detectedModels: [],
  });
});

it('keeps stem audio in output buffers and resolves without metadata', () => {
  const kt = section(
    'android/src/main/java/com/sherpaonnx/separation/facade/SherpaOnnxSeparationHelper.kt',
    'fun separateOfflineAudioBuffers(',
    'fun getSampleRate('
  );
  const ios = section(
    'ios/separation/bridge/SherpaOnnx+SeparationOffline.mm',
    '- (void)separateOfflineAudioBuffers:',
    '- (void)getSeparationSampleRate:'
  );
  expect(kt).toContain('promise.resolve(null)');
  expect(kt).not.toMatch(/Arguments\.createMap|ToWritable\(/);
  expect(ios).toContain('resolve(nil)');
  expect(ios).not.toMatch(/resolve\(@\{/);
  expect(
    source('android/src/main/cpp/jni/separation/sherpa-onnx-separation-jni.cpp')
  ).not.toContain('NewHashMap(');
});
