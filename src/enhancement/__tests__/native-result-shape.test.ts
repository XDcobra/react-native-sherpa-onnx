import {
  expectDetectShape,
  expectNativeShape,
} from '../../../test/jest/nativeResultShape';

it('keeps the enhancement detect fields on a hit and a miss', () => {
  expectDetectShape('enhance', 'gtcrn', 'model', true);
});

it('keeps the enhancement init fields', () => {
  expectNativeShape('enhance_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'gtcrn',
    sampleRate: 16000,
    detectedModels: [],
  });
  expectNativeShape('enhance_stream_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'gtcrn',
    sampleRate: 16000,
    frameShiftInSamples: 160,
  });
});

it('reports unknown for a blank init model type', () => {
  expectNativeShape('enhance_blank_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'unknown',
    sampleRate: 16000,
    detectedModels: [],
  });
  expectNativeShape('enhance_stream_blank_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'unknown',
    sampleRate: 16000,
    frameShiftInSamples: 160,
  });
});
