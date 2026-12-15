/**
 * Helpers that only the SDK's own modules call are not part of a package entry point: the public
 * `index` files do not export them (the modules import them from their own files).
 */
import { readFileSync } from 'fs';
import { join } from 'path';

const entry = (rel: string) =>
  readFileSync(join(__dirname, '..', rel, 'index.ts'), 'utf8').replace(
    /\/\*[\s\S]*?\*\/|\/\/[^\n]*/g,
    ''
  );

describe('package entry points keep internal helpers private', () => {
  it.each([
    ['audiobuffer', /resolveOfflineRunAudioBufferId/],
    ['fileio', /isConcreteFileSource|isValidFileSource/],
    ['kws', /buildKwsInitBridgeOptions/],
    ['audio-tagging', /buildAudioTaggingInitBridgeOptions/],
    ['language-identification', /languageIdNativeBridge/],
  ])('%s does not export its internal helper', (dir, pattern) => {
    expect(entry(dir)).not.toMatch(pattern);
  });
});
