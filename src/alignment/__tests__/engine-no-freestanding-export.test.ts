jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn(),
  },
}));

jest.mock('../../detect', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      detect: jest.fn(),
    }
  )
);

jest.mock('../../utils', () => ({
  resolveBundledAssetPath: jest.fn(),
}));

import * as alignment from '../index';

describe('alignment public exports', () => {
  it('does not expose the freestanding alignTextToAudio export', () => {
    expect(
      (alignment as Record<string, unknown>).alignTextToAudio
    ).toBeUndefined();
  });

  it('does not expose assertAlignmentGranularityForMode', () => {
    expect(
      (alignment as Record<string, unknown>).assertAlignmentGranularityForMode
    ).toBeUndefined();
  });

  it('exports only the runtime alignment APIs', () => {
    expect(Object.keys(alignment).sort()).toEqual([
      'ALIGNMENT_MODEL_TYPES',
      'AlignmentErrorCode',
      'OrchestrationErrorCode',
      'applyVocabRomanizerToProfile',
      'assertAlignmentCustomConfig',
      'createAlignment',
      'detectAlignmentModel',
      'getRomanizer',
      'hasAlignableAlignmentLetters',
      'identityRomanizer',
      'inferRomanizerFromVocabTokens',
      'isOrchestrationCancelledError',
      'latinDiacriticRomanizer',
      'prepareAlignmentTranscript',
      'resolveAlignmentCustomConfigPaths',
      'resolveAlignmentOnnxPath',
      'resolveAlignmentPackProfile',
      'tokensFromVocabJson',
      'uromanRomanizer',
    ]);
  });
});
