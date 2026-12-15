import { readFileSync } from 'fs';
import { join } from 'path';
import {
  requiresVoiceCloneForNumSteps,
  supportsNumSteps,
} from '../tts/numStepsPolicy';
import { TTS_MODEL_TYPES } from '../tts/types';

const root = join(__dirname, '..', '..');
const read = (path: string) => readFileSync(join(root, path), 'utf8');

// Normalize spaces between tokens, preserving identifier boundaries.
function normalize(source: string): string {
  return source
    .replace(/\/\*[\s\S]*?\*\/|\/\/[^\n]*/g, ' ')
    .replace(/\s+/g, ' ')
    .replace(/ *([(){}:=,;]) */g, '$1');
}

function readNativeTtsKinds(
  name: string,
  source = read(
    'android/src/main/cpp/tts/sherpa-onnx-tts-generation-options.cpp'
  )
): string[] {
  const body = normalize(source).match(
    new RegExp(`bool ${name}\\(TtsModelKind kind\\)\\{([^}]+)\\}`)
  )?.[1];
  if (!body) throw new Error(`Missing native TTS policy ${name}`);
  const kinds = [...body.matchAll(/kind==TtsModelKind::k(\w+)/g)];
  return kinds.map((match) => match[1]!.toLowerCase()).sort();
}

it('ignores formatting and commented-out alternatives in native policies', () => {
  expect(
    readNativeTtsKinds(
      'Example',
      `
    bool Example (
      TtsModelKind kind
    ) {
      // return kind == TtsModelKind::kPocket;
      return kind /* policy */ == TtsModelKind :: kZipvoice;
    }`
    )
  ).toEqual(['zipvoice']);
});

it('matches native numSteps model policies', () => {
  expect(TTS_MODEL_TYPES.filter(supportsNumSteps).sort()).toEqual(
    readNativeTtsKinds('KindSupportsNumSteps')
  );
  expect(TTS_MODEL_TYPES.filter(requiresVoiceCloneForNumSteps).sort()).toEqual(
    readNativeTtsKinds('KindNeedsVoiceCloneForNumSteps')
  );
});

it('keeps the TypeScript segment page cap at the native 4096 limit', () => {
  const ts = read('src/segmentbuffer/index.ts');
  const cpp = read('android/src/main/cpp/segmentbuffer/SegmentRegistry.h');
  const tsCap = Number(
    normalize(ts).match(/const SEGMENT_TM_MAX_PAGE_COUNT=(\d+);/)?.[1]
  );
  const cppCap = Number(
    normalize(cpp).match(/SEG_TM_MAX_PAGE_COUNT=(\d+);/)?.[1]
  );
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt'
  );
  const kotlinCap = Number(
    normalize(kotlin).match(/val SEGMENT_TM_MAX_PAGE_COUNT=(\d+)\b/)?.[1]
  );
  expect(kotlinCap).toBe(tsCap);
  expect(normalize(kotlin)).toContain(
    'minOf(requested,SEGMENT_TM_MAX_PAGE_COUNT)'
  );
  expect(tsCap).toBe(4096);
  expect(cppCap).toBe(tsCap);
});
