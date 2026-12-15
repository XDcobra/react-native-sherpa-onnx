/**
 * A file-valued init option is a FileSource, not a plain path string: TTS `ruleFsts` / `ruleFars`
 * and KWS `keywordsPath` resolve through the one resolver like their STT counterparts.
 */
import { readFileSync } from 'fs';
import { join } from 'path';

const read = (rel: string) => readFileSync(join(__dirname, '..', rel), 'utf8');

describe('file-valued init options are FileSources', () => {
  it.each([
    ['tts/types.ts', 'ruleFsts'],
    ['tts/types.ts', 'ruleFars'],
    ['kws/types.ts', 'keywordsPath'],
  ])('%s %s is not a plain string', (file, key) => {
    const line = read(file)
      .split('\n')
      .find((l) => new RegExp(`^\\s+${key}\\?:`).test(l));
    expect(line).toBeDefined();
    expect(line).toMatch(/FileSource/);
    expect(line).not.toMatch(/\bstring\b/);
  });
});
