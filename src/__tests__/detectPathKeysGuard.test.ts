/**
 * The native PATH_TABLE rows (android/src/main/cpp/jni/model_detect/common/
 * sherpa-onnx-model-path-fill.cpp) are the one list of the path keys of each detect category.
 * `src/detect/detectPathKeys.ts` mirrors them key for key and in order; every detect facade
 * picks its paths through `pickDetectPaths` instead of keeping a key list of its own.
 */
import { readFileSync } from 'fs';
import { join } from 'path';
import * as keys from '../detect/detectPathKeys';

const ROOT = join(__dirname, '..', '..');
const PATH_FILL = join(
  ROOT,
  'android/src/main/cpp/jni/model_detect/common/sherpa-onnx-model-path-fill.cpp'
);

/** PATH_TABLE type name -> exported TS array. */
const TABLES: Record<string, readonly string[]> = {
  SttModelPaths: keys.STT_DETECT_PATH_KEYS,
  TtsModelPaths: keys.TTS_DETECT_PATH_KEYS,
  VadModelPaths: keys.VAD_DETECT_PATH_KEYS,
  EnhancementModelPaths: keys.ENHANCEMENT_DETECT_PATH_KEYS,
  SeparationModelPaths: keys.SEPARATION_DETECT_PATH_KEYS,
  SpeakerEmbeddingModelPaths: keys.SPEAKER_EMBEDDING_DETECT_PATH_KEYS,
  DiarizationModelPaths: keys.DIARIZATION_DETECT_PATH_KEYS,
  PunctuationModelPaths: keys.PUNCTUATION_DETECT_PATH_KEYS,
  AlignmentModelPaths: keys.ALIGNMENT_DETECT_PATH_KEYS,
  OcrModelPaths: keys.OCR_DETECT_PATH_KEYS,
  LanguageIdModelPaths: keys.LANGUAGE_ID_DETECT_PATH_KEYS,
  KwsModelPaths: keys.KWS_DETECT_PATH_KEYS,
  AudioTaggingModelPaths: keys.AUDIO_TAGGING_DETECT_PATH_KEYS,
  OnlineSttModelPaths: keys.ONLINE_STT_DETECT_PATH_KEYS,
};

function parseTables(): Map<string, string[]> {
  const text = readFileSync(PATH_FILL, 'utf8');
  const out = new Map<string, string[]>();
  const re = /^PATH_TABLE\((\w+),(.*?)\)\n\n/gms;
  for (const m of text.matchAll(re)) {
    const name = m[1]!;
    const rowKeys = [
      ...m[2]!.matchAll(/PATH_FIELD\(\s*\w+\s*,\s*"([^"]+)"/g),
    ].map((r) => r[1]!);
    out.set(name, rowKeys);
  }
  return out;
}

describe('detectPathKeys vs native PATH_TABLE', () => {
  const native = parseTables();

  it('parses every PATH_TABLE and has a TS list for each', () => {
    expect([...native.keys()].sort()).toEqual(Object.keys(TABLES).sort());
    expect(native.size).toBe(14);
    // A PATH_TABLE the parser missed would hide a row.
    const text = readFileSync(PATH_FILL, 'utf8');
    expect((text.match(/^PATH_TABLE\(/gm) ?? []).length).toBe(native.size);
  });

  it('exports no path key array without a PATH_TABLE', () => {
    const exported = Object.keys(keys).filter((k) =>
      k.endsWith('_DETECT_PATH_KEYS')
    );
    expect(exported).toHaveLength(Object.keys(TABLES).length);
  });

  for (const [name, tsKeys] of Object.entries(TABLES)) {
    it(`${name} rows equal the TS list, in order`, () => {
      expect(native.get(name)).toBeDefined();
      expect([...tsKeys]).toEqual(native.get(name));
    });
  }
});

describe('detect facades use the shared mapper or picker', () => {
  const facades = [
    'alignment/index.ts',
    'alignment/resolveAlignmentOnnxPath.ts',
    'audio-tagging/detectAudioTaggingModel.ts',
    'diarization/detectDiarizationModel.ts',
    'enhancement/index.ts',
    'kws/detectKwsModel.ts',
    'language-identification/detectLanguageIdModel.ts',
    'ocr/index.ts',
    'punctuation/detect.ts',
    'separation/index.ts',
    'speaker-embedding/index.ts',
    'stt/index.ts',
    'tts/index.ts',
    'vad/engine.ts',
  ];
  for (const file of facades) {
    it(`${file} picks through shared detect code`, () => {
      const text = readFileSync(join(ROOT, 'src', file), 'utf8');
      expect(text).toMatch(/\b(?:mapDetectResult|pickDetectPaths)\(/);
      expect(text).not.toMatch(/\bpathFromRaw\b|\breadNonEmptyPath\b/);
      expect(text).not.toContain('readNonEmptyDetectPathsMap');
      // No hand-built key list: a path read by key from the native map.
      expect(text).not.toMatch(/raw\.paths\??\.\w+/);
    });
  }

  it('the shared mapper uses the one picker', () => {
    const text = readFileSync(
      join(ROOT, 'src/detect/mapDetectResult.ts'),
      'utf8'
    );
    expect(text).toContain('pickDetectPaths(raw.paths, pathKeys)');
  });

  it('the public path types are derived from the arrays', () => {
    const text = readFileSync(join(ROOT, 'src/types/modelDetect.ts'), 'utf8');
    expect(text).not.toMatch(/paths\?: \{/);
    expect(text).not.toContain('Record<string, string>');
  });
});
