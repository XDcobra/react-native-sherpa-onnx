import {
  expectDetectShape,
  expectNativeShape,
} from '../../../test/jest/nativeResultShape';

it('keeps the alignment detect fields on a hit and a miss', () => {
  expectDetectShape('align', 'wav2vec2', 'vocab', false);
});

it('keeps the alignment init fields', () => {
  expectNativeShape('align_init', {
    instanceId: 'a',
    hasModel: true,
    vocabPath: '/v',
    executionProvider: 'cpu',
    providerAttempts: [],
  });
  expectNativeShape('align_empty_init', { instanceId: 'a', hasModel: false });
});
