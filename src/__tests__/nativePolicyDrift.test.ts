import { readFileSync } from 'fs';
import { join } from 'path';
import {
  requiresVoiceCloneForNumSteps,
  supportsNumSteps,
} from '../tts/numStepsPolicy';
import { TTS_MODEL_TYPES } from '../tts/types';

const root = join(__dirname, '..', '..');
const read = (path: string) => readFileSync(join(root, path), 'utf8');

function readNativeTtsKinds(name: string): string[] {
  const source = read(
    'android/src/main/cpp/tts/sherpa-onnx-tts-generation-options.cpp'
  );
  const body = source.match(
    new RegExp(`bool ${name}\\(TtsModelKind kind\\)\\s*\\{([^}]+)\\}`)
  )?.[1];
  if (!body) throw new Error(`Missing native TTS policy ${name}`);
  const kinds = [...body.matchAll(/kind\s*==\s*TtsModelKind::k(\w+)/g)];
  return kinds.map((match) => match[1]!.toLowerCase()).sort();
}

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
    ts.match(/\bconst SEGMENT_TM_MAX_PAGE_COUNT\s*=\s*(\d+)\s*;/)?.[1]
  );
  const cppCap = Number(
    cpp.match(/\bSEG_TM_MAX_PAGE_COUNT\s*=\s*(\d+)\s*;/)?.[1]
  );
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt'
  );
  const kotlinCap = Number(
    kotlin.match(/\bval SEGMENT_TM_MAX_PAGE_COUNT\s*=\s*(\d+)\b/)?.[1]
  );
  expect(kotlinCap).toBe(tsCap);
  expect(kotlin).toMatch(/minOf\(requested,\s*SEGMENT_TM_MAX_PAGE_COUNT\)/);
  expect(tsCap).toBe(4096);
  expect(cppCap).toBe(tsCap);
});
