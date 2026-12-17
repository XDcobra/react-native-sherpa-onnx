import { modelDirectionMismatch } from '../modelDirectionMismatch';

const code = 'PUNCTUATION_INVALID_ARGUMENT';

// The message details are mirrored in PunctuationInitResolve.DirectionMismatchMessagesMatchJavaScript.
describe('modelDirectionMismatch', () => {
  it.each([
    [
      'streaming',
      'createStreamingPunctuation',
      'model is incompatible with streaming; createStreamingPunctuation needs a streaming model',
    ],
    [
      'offline',
      'createPunctuation',
      'model is streaming-only; createPunctuation needs an offline model',
    ],
  ] as const)(
    'reports the %s direction with the native message detail',
    (direction, factory, detail) => {
      expect(modelDirectionMismatch(code, factory, direction)).toMatchObject({
        code,
        message: `${code}: ${detail}`,
      });
    }
  );
});
