/**
 * The per-model STT switches cross the bridge under their public names, and
 * both native readers (the Android JNI and the iOS bridge) read every one of
 * them: a key a reader does not know is silently ignored on device.
 */
import { readFileSync } from 'fs';
import { join } from 'path';
import { buildSttInitBridgeOptions } from '../sttNativeBridge';

jest.mock('../../detect/resolveModelInput', () => ({
  resolveFileSourceForModelInit: jest.fn(async () => '/models/stt'),
  resolveFileSourceForModelFile: jest.fn(
    async (source: { path: string }) => source.path
  ),
  resolveModelFileSources: jest.fn(async () => ({})),
}));

const ROOT = join(__dirname, '..', '..', '..');
const JNI = readFileSync(
  join(ROOT, 'android/src/main/cpp/jni/stt/sherpa-onnx-stt-jni.cpp'),
  'utf8'
);
const IOS = readFileSync(
  join(ROOT, 'ios/stt/bridge/SherpaOnnx+STT.mm'),
  'utf8'
);

// Block name -> (JNI fill function, iOS dictionary variable).
const READERS: Record<string, { jni: string; ios: string }> = {
  whisper: { jni: 'FillWhisperOpts', ios: 'w' },
  senseVoice: { jni: 'FillSenseVoiceOpts', ios: 'sv' },
  canary: { jni: 'FillCanaryOpts', ios: 'c' },
  funasrNano: { jni: 'FillFunasrOpts', ios: 'fn' },
  cohereTranscribe: { jni: 'FillCohereOpts', ios: 'cohere' },
};

function jniKeys(fn: string): Set<string> {
  const start = JNI.indexOf(`void ${fn}(`);
  expect(start).toBeGreaterThan(-1);
  const body = JNI.slice(start, JNI.indexOf('\n}\n', start));
  return new Set([...body.matchAll(/m\.count\("(\w+)"\)/g)].map((x) => x[1]!));
}

function iosKeys(v: string): Set<string> {
  const re = new RegExp(`\\b${v}\\[@"(\\w+)"\\]`, 'g');
  return new Set([...IOS.matchAll(re)].map((x) => x[1]!));
}

describe('STT model option switches on the wire', () => {
  const modelOptions = {
    whisper: { enableTokenTimestamps: true, enableSegmentTimestamps: true },
    senseVoice: { enableItn: false },
    canary: { enablePunctuation: false },
    funasrNano: { enableItn: false },
    cohereTranscribe: { enablePunctuation: false, enableItn: false },
  };

  it('passes the switches to native as given', async () => {
    const bridge = await buildSttInitBridgeOptions({
      modelSource: { kind: 'fs', path: '/models/stt' },
      modelType: 'sense_voice',
      modelOptions,
    });
    expect(bridge.modelOptions).toEqual(modelOptions);
  });

  it.each(Object.keys(modelOptions))(
    'both native readers read every %s switch',
    (block) => {
      const keys = Object.keys(
        modelOptions[block as keyof typeof modelOptions]
      );
      const reader = READERS[block]!;
      const jni = jniKeys(reader.jni);
      const ios = iosKeys(reader.ios);
      for (const key of keys) {
        expect({ block, key, jni: jni.has(key) }).toEqual({
          block,
          key,
          jni: true,
        });
        expect({ block, key, ios: ios.has(key) }).toEqual({
          block,
          key,
          ios: true,
        });
      }
    }
  );
});
