import {
  getTtsLanguageSupport,
  supportsLexiconLanguageId,
} from '../languagePolicy';

describe('languagePolicy', () => {
  it('treats kitten as a lexicon model type', () => {
    expect(supportsLexiconLanguageId('kitten')).toBe(true);
    expect(supportsLexiconLanguageId('vits')).toBe(true);
    expect(supportsLexiconLanguageId('pocket')).toBe(false);
    expect(supportsLexiconLanguageId('supertonic')).toBe(false);
  });

  it('offers only controls supported by the family and available lexicons', () => {
    const lexiconLanguages = [{ id: 'en', path: '/models/lexicon-en.txt' }];
    expect(getTtsLanguageSupport('kokoro', { lexiconLanguages })).toEqual({
      mechanisms: ['lexiconReinit', 'synthesisLang'],
      lexiconLanguages,
    });
    expect(getTtsLanguageSupport('kokoro').mechanisms).toEqual([
      'synthesisLang',
    ]);
    expect(
      getTtsLanguageSupport('unknown', { lexiconLanguages }).mechanisms
    ).toEqual([]);
  });
});
