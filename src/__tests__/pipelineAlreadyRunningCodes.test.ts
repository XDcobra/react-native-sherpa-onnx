import * as fs from 'fs';
import * as path from 'path';
import { AudioTaggingErrorCode } from '../audio-tagging/types';
import { DiarizationErrorCode } from '../diarization/types';
import { EnhancementErrorCode } from '../enhancement/customConfig';
import { KwsErrorCode } from '../kws/customConfig';
import { LanguageIdErrorCode } from '../language-identification/types';
import { PunctuationErrorCode } from '../punctuation/customConfig';
import { SeparationErrorCode } from '../separation/customConfig';
import { SttErrorCode } from '../stt/types';
import { TtsErrorCode } from '../tts/customConfig';
import { VadErrorCode } from '../vad/customConfig';

const root = path.resolve(__dirname, '..', '..');

const sources = (dir: string, exts: RegExp): string[] => {
  const out: string[] = [];
  const walk = (d: string) => {
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const p = path.join(d, e.name);
      if (e.isDirectory()) {
        if (e.name !== '__tests__') walk(p);
      } else if (exts.test(e.name)) {
        out.push(p);
      }
    }
  };
  walk(path.join(root, dir));
  return out;
};

/** Every `<MODULE>_PIPELINE_ALREADY_RUNNING` a native start rejects with. */
const nativeCodes = (): string[] => {
  const found = new Set<string>();
  const files = [
    ...sources('android/src/main', /\.(kt|cpp|h)$/),
    ...sources('ios', /\.(mm|m|h)$/),
  ];
  for (const f of files) {
    const src = fs.readFileSync(f, 'utf8');
    for (const m of src.matchAll(
      /"([A-Z][A-Z_]*_PIPELINE_ALREADY_RUNNING)"/g
    )) {
      found.add(m[1]!);
    }
  }
  return [...found].sort();
};

/**
 * The busy step of a start (refuse, or a replace whose old pipeline did not stop in time) rejects
 * with the module's `<MODULE>_PIPELINE_ALREADY_RUNNING`: each one is a public code of its module.
 */
describe('pipeline already running codes', () => {
  const codeObjects: Record<string, Record<string, string>> = {
    AUDIO_TAGGING: AudioTaggingErrorCode,
    DIARIZATION: DiarizationErrorCode,
    ENHANCEMENT: EnhancementErrorCode,
    KWS: KwsErrorCode,
    LANGUAGE_ID: LanguageIdErrorCode,
    PUNCTUATION: PunctuationErrorCode,
    SEPARATION: SeparationErrorCode,
    STT: SttErrorCode,
    TTS: TtsErrorCode,
    VAD: VadErrorCode,
  };
  // Modules without a code object document their codes in @throws only.
  const throwsOnly: Record<string, string> = {
    SPEAKER_IDENTIFICATION: 'src/speaker-identification/types.ts',
  };

  const codes = nativeCodes();

  it('finds the native codes', () => {
    expect(codes.length).toBeGreaterThanOrEqual(11);
  });

  it.each(codes)('%s is a public TS code', (code) => {
    const mod = code.slice(0, -'_PIPELINE_ALREADY_RUNNING'.length);
    const obj = codeObjects[mod];
    if (obj) {
      expect(obj.PIPELINE_ALREADY_RUNNING).toBe(code);
    } else {
      expect(throwsOnly[mod]).toBeDefined();
      const src = fs.readFileSync(path.join(root, throwsOnly[mod]!), 'utf8');
      expect(src).toContain(`@throws {Error} \`${code}\``);
    }
  });

  it.each(codes)('%s is in the docs', (code) => {
    const docs = sources('docs', /\.md$/)
      .filter((p) => !p.includes(`${path.sep}internal${path.sep}`))
      .map((p) => fs.readFileSync(p, 'utf8'));
    expect(docs.some((d) => d.includes(`| \`${code}\` |`))).toBe(true);
  });
});
