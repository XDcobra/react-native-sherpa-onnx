import {
  expectDetectShape,
  expectNativeShape,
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
