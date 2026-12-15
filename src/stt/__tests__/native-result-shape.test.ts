import {
  expectDetectShape,
  expectNativeShape,
} from '../../../test/jest/nativeResultShape';

it('keeps the stt detect fields on a hit and a miss', () => {
  expectDetectShape(
    'stt',
    'transducer',
    'qnnEncoder',
    true,
    { isHardwareSpecificUnsupported: false },
    { isHardwareSpecificUnsupported: true }
  );
});

it('keeps the stt init fields', () => {
  expectNativeShape('stt_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'whisper',
    decodingMethod: 'greedy_search',
    detectedModels: [{ type: 'whisper', modelDir: '/m' }],
  });
  expectNativeShape('stt_stream_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
  });
});

it('reports unknown for a blank init model type', () => {
  expectNativeShape('stt_blank_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'unknown',
    decodingMethod: '',
    detectedModels: [],
  });
});
