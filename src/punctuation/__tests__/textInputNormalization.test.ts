import {
  DEFAULT_OFFLINE_TEXT_INPUT_NORMALIZATION,
  DEFAULT_STREAMING_TEXT_INPUT_NORMALIZATION,
  defaultTextInputNormalization,
  normalizePunctuationInputText,
  resolveTextInputNormalization,
} from '../textInputNormalization';

describe('textInputNormalization', () => {
  it('keeps the input casing by default for offline CT-Transformer', () => {
    expect(resolveTextInputNormalization('offline')).toBe('none');
    expect(resolveTextInputNormalization('offline', undefined)).toBe('none');
    expect(resolveTextInputNormalization('offline', null)).toBe('none');
    expect(DEFAULT_OFFLINE_TEXT_INPUT_NORMALIZATION).toBe('none');
    expect(defaultTextInputNormalization('offline')).toBe('none');
  });

  it('lowercases by default for streaming CNN-BiLSTM', () => {
    expect(resolveTextInputNormalization('streaming')).toBe('lower');
    expect(resolveTextInputNormalization('streaming', undefined)).toBe('lower');
    expect(DEFAULT_STREAMING_TEXT_INPUT_NORMALIZATION).toBe('lower');
    expect(defaultTextInputNormalization('streaming')).toBe('lower');
  });

  it('honors an explicit value for both families', () => {
    expect(resolveTextInputNormalization('offline', 'lower')).toBe('lower');
    expect(resolveTextInputNormalization('offline', 'none')).toBe('none');
    expect(resolveTextInputNormalization('streaming', 'none')).toBe('none');
    expect(resolveTextInputNormalization('streaming', 'lower')).toBe('lower');
  });

  it('lowercases ASR uppercase input', () => {
    expect(
      normalizePunctuationInputText("HELLO WORLD I CAN'T COMPLAIN", 'lower')
    ).toBe("hello world i can't complain");
  });

  it('leaves text unchanged when mode is none', () => {
    expect(normalizePunctuationInputText('HELLO', 'none')).toBe('HELLO');
  });
});
