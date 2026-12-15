import {
  expectDetectShape,
  expectNativeShape,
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
