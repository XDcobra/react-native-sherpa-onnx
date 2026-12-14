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

  it('stops the live pipeline of the engines that start one on destroy', () => {
    const withPipelines = [
      'stt/index.ts',
      'stt/streaming.ts',
      'tts/index.ts',
      'punctuation/offline.ts',
      'punctuation/streaming.ts',
      'enhancement/index.ts',
      'enhancement/streaming.ts',
      'separation/index.ts',
      'language-identification/createLanguageId.ts',
      'audio-tagging/createAudioTagging.ts',
      'speaker-identification/index.ts',
      'kws/createKws.ts',
      'diarization/streaming.ts',
      'vad/engine.ts',
    ];
    for (const file of withPipelines) {
      expect({
        file,
        tracked: /\blifecycle\.trackPipeline\(/.test(read(file)),
      }).toEqual({ file, tracked: true });
    }
  });
});
