import * as fs from 'fs';
import * as path from 'path';

const src = path.resolve(__dirname, '..', '..');

/** Every engine whose destroyed guard and destroy run through `createEngineLifecycle`. */
const ENGINES = [
  'alignment/engine.ts',
  'audio-tagging/createAudioTagging.ts',
  'diarization/index.ts',
  'diarization/streaming.ts',
  'enhancement/index.ts',
  'enhancement/streaming.ts',
  'kws/createKws.ts',
  'language-identification/createLanguageId.ts',
  'pcm/pcmPlayer.ts',
  'punctuation/offline.ts',
  'punctuation/streaming.ts',
  'separation/index.ts',
  'speaker-embedding/engine.ts',
  'speaker-embedding/manager.ts',
  'speaker-identification/index.ts',
  'stt/index.ts',
  'stt/streaming.ts',
  'tts/index.ts',
  'vad/engine.ts',
];

/** Engines that keep their own flag, each with the reason. */
const OWN_DESTROY_FLAG: Record<string, string> = {
  'ocr/index.ts':
    'a call after destroy is OCR_INSTANCE_NOT_FOUND (the catalog has no OCR_DESTROYED)',
  'audiomix/index.ts':
    'a call after destroy is AUDIO_MIX_NOT_FOUND (the catalog has no destroyed code)',
  'audiopeaks/index.ts':
    'a call after destroy is AUDIO_PEAKS_NOT_FOUND (the catalog has no destroyed code)',
  'videopreview/player.ts':
    'the player separates its own destroy from an error and has no native instance to free',
};

const read = (rel: string) =>
  fs
    .readFileSync(path.join(src, rel), 'utf8')
    .replace(/\/\*[\s\S]*?\*\//g, '')
    .replace(/^\s*\/\/.*$/gm, '');

function sources(dir = src, out: string[] = []): string[] {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      if (entry.name !== '__tests__') sources(full, out);
    } else if (/\.tsx?$/.test(entry.name)) {
      out.push(path.relative(src, full));
    }
  }
  return out;
}

describe('engine lifecycle parity', () => {
  it('runs the guard and the destroy of every engine through createEngineLifecycle', () => {
    for (const file of ENGINES) {
      const text = read(file);
      expect({
        file,
        lifecycle: /\bcreateEngineLifecycle\(/.test(text),
      }).toEqual({ file, lifecycle: true });
      expect({ file, destroyOnce: /\.destroyOnce\(/.test(text) }).toEqual({
        file,
        destroyOnce: true,
      });
    }
  });

  it('keeps no hand-written destroyed flag outside the listed exceptions', () => {
    const offenders = sources().filter(
      (rel) =>
        rel !== 'engine/engineLifecycle.ts' &&
        !(rel in OWN_DESTROY_FLAG) &&
        /\blet\s+(?:destroyed|isDestroyed|released)\b/.test(read(rel))
    );
    expect(offenders).toEqual([]);
  });

  it('lists only exceptions that still keep their own flag', () => {
    for (const file of Object.keys(OWN_DESTROY_FLAG)) {
      expect({
        file,
        flag: /\blet\s+(?:destroyed|isDestroyed|released)\b/.test(read(file)),
      }).toEqual({ file, flag: true });
    }
  });

  it('tracks every live start path through the engine lifecycle', () => {
    // file -> the call(s) that start a live pipeline; each must sit inside the argument list of
    // lifecycle.trackPipeline(...) or lifecycle.startPipeline(...).
    const starts: Record<string, RegExp[]> = {
      'stt/index.ts': [/\btranscribeLiveOverload\(/],
      'tts/index.ts': [/\bsynthesizeLiveOverload\(/],
      'punctuation/offline.ts': [/\bpunctuateLiveOverload\(/],
      'enhancement/index.ts': [/\benhanceLiveOverload\(/],
      'enhancement/streaming.ts': [/\bcreateLivePipelineHandle\(/],
      'punctuation/streaming.ts': [/\bcreateLivePipelineHandle\(/],
      'separation/index.ts': [/\bseparateLiveOverload\(/],
      'language-identification/createLanguageId.ts': [
        /\bidentifyLiveOverload\(/,
      ],
      'audio-tagging/createAudioTagging.ts': [/\btagLiveOverload\(/],
      'speaker-identification/index.ts': [/await labelLiveSegments\(/],
      'diarization/streaming.ts': [/\bcreateLivePipelineHandle\(/],
      'stt/streaming.ts': [/\bSherpaOnnx\.startSttPipeline\(/],
      'kws/createKws.ts': [/\bSherpaOnnx\.startKwsPipeline\(/],
      'vad/engine.ts': [/\bSherpaOnnx\.startVadPipeline\(/],
    };
    const wrapper =
      /\blifecycle\.(?:trackPipeline|startPipeline)(?:<[^>]*>)?\(/g;
    const enclosed = (text: string, at: number): boolean => {
      for (const m of text.matchAll(wrapper)) {
        const open = m.index! + m[0].length - 1;
        if (open > at) break;
        let depth = 0;
        for (let i = open; i < text.length; i++) {
          if (text[i] === '(') depth++;
          else if (text[i] === ')' && --depth === 0) {
            if (i > at) return true;
            break;
          }
        }
      }
      return false;
    };
    for (const [file, patterns] of Object.entries(starts)) {
      const text = read(file);
      for (const pattern of patterns) {
        const global = new RegExp(pattern.source, 'g');
        // Calls, not the definition of the helper.
        const calls = [...text.matchAll(global)].filter(
          (m) => !/function\s+$/.test(text.slice(0, m.index))
        );
        expect({
          file,
          pattern: String(pattern),
          calls: calls.length > 0,
        }).toEqual({ file, pattern: String(pattern), calls: true });
        for (const call of calls) {
          expect({
            file,
            pattern: String(pattern),
            tracked: enclosed(text, call.index!),
          }).toEqual({ file, pattern: String(pattern), tracked: true });
        }
      }
    }
  });

  it('bans a hand-written destroyed flag under any name', () => {
    const offenders = sources().filter(
      (rel) =>
        rel !== 'engine/engineLifecycle.ts' &&
        !(rel in OWN_DESTROY_FLAG) &&
        /\b(?:let|var|private|readonly)\s+_?\w*(?:destroyed|released)\w*\b|\bthis\.\w*(?:destroyed|released)\w*\s*=/i.test(
          read(rel)
        )
    );
    expect(offenders).toEqual([]);
  });
});
