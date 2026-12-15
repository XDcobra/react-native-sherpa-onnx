/**
 * The per-model STT switches cross the bridge under their public names and are parsed in one
 * place, the shared C++ (`sherpa-onnx-stt-model-options.cpp`), on both platforms. The key lists
 * below come from the public interfaces, so a key the parser does not read (it would be silently ignored
 * on device) or a native reader that bypasses the shared parse fails here.
 */
import { readFileSync } from 'fs';
import { join } from 'path';
import { buildSttInitBridgeOptions } from '../sttNativeBridge';

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/stt'),
      file: jest.fn(async (source: { path: string }) => source.path),
      files: jest.fn(async () => ({})),
    }
  )
);

const ROOT = join(__dirname, '..', '..', '..');
const read = (p: string) => readFileSync(join(ROOT, p), 'utf8');
const PARSER = read(
  'android/src/main/cpp/stt/sherpa-onnx-stt-model-options.cpp'
);
const TYPES = read('src/stt/types.ts');
const JNI = read('android/src/main/cpp/jni/stt/sherpa-onnx-stt-jni.cpp');
const IOS = read('ios/stt/bridge/SherpaOnnx+STT.mm');
const INIT_CPP = read('android/src/main/cpp/stt/sherpa-onnx-stt-init.cpp');
const KOTLIN = read(
  'android/src/main/java/com/sherpaonnx/stt/facade/SherpaOnnxSttHelper.kt'
);
const KOTLIN_WIRE = read(
  'android/src/main/java/com/sherpaonnx/bridge/TypedOptionMap.kt'
);

// modelOptions block -> (public interface, parser block name).
const BLOCKS: Record<string, { iface: string; parser: string }> = {
  whisper: { iface: 'SttWhisperModelOptions', parser: 'whisper' },
  senseVoice: { iface: 'SttSenseVoiceModelOptions', parser: 'senseVoice' },
  canary: { iface: 'SttCanaryModelOptions', parser: 'canary' },
  funasrNano: { iface: 'SttFunAsrNanoModelOptions', parser: 'funasrNano' },
  qwen3Asr: { iface: 'SttQwen3AsrModelOptions', parser: 'qwen3Asr' },
  cohereTranscribe: {
    iface: 'SttCohereTranscribeModelOptions',
    parser: 'cohereTranscribe',
  },
};

/** The property names of an exported interface of types.ts. */
function interfaceKeys(name: string): string[] {
  const start = TYPES.indexOf(`export interface ${name} {`);
  expect(start).toBeGreaterThan(-1);
  const body = TYPES.slice(start, TYPES.indexOf('\n}\n', start));
  return [...body.matchAll(/^ {2}(\w+)\??:/gm)].map((m) => m[1]!);
}

/** The keys the shared parser reads for one block. */
function parserKeys(block: string): Set<string> {
  const start = PARSER.indexOf(`ParseBlock("${block}"`);
  expect(start).toBeGreaterThan(-1);
  const body = PARSER.slice(start, PARSER.indexOf('}, &present)', start));
  return new Set([...body.matchAll(/r\.\w+\s*\("(\w+)"/g)].map((x) => x[1]!));
}

describe('STT model options on the wire', () => {
  it('forwards numbers, strings and booleans unchanged', async () => {
    const modelOptions = {
      whisper: { tailPaddings: 12345678, enableTokenTimestamps: true },
      senseVoice: { enableItn: false },
      canary: { enablePunctuation: false },
      funasrNano: { enableItn: false, seed: 123456789 },
      qwen3Asr: { seed: 123456789, maxNewTokens: 12345678, hotwords: 'a, b' },
      cohereTranscribe: { enablePunctuation: false, enableItn: false },
    };
    const bridge = await buildSttInitBridgeOptions({
      modelSource: { kind: 'fs', path: '/models/stt' },
      modelType: 'sense_voice',
      modelOptions,
    });
    expect(bridge.modelOptions).toEqual(modelOptions);
  });

  it.each(Object.keys(BLOCKS))(
    'the shared parser reads every public %s key',
    (block) => {
      const keys = interfaceKeys(BLOCKS[block]!.iface);
      expect(keys.length).toBeGreaterThan(0);
      const parsed = parserKeys(BLOCKS[block]!.parser);
      expect({ block, missing: keys.filter((k) => !parsed.has(k)) }).toEqual({
        block,
        missing: [],
      });
      expect({
        block,
        extra: [...parsed].filter((k) => !keys.includes(k)),
      }).toEqual({
        block,
        extra: [],
      });
    }
  );

  it('every block of SttModelOptions has a parser entry', () => {
    const start = TYPES.indexOf('export interface SttModelOptions {');
    const body = TYPES.slice(start, TYPES.indexOf('\n}\n', start));
    const blocks = [...body.matchAll(/^ {2}(\w+)\??:/gm)].map((m) => m[1]!);
    expect(blocks.sort()).toEqual(Object.keys(BLOCKS).sort());
  });

  it('neither bridge parses options on its own', () => {
    // Android: typed values to the JNI, parsed once in C++; no text round trip.
    expect(JNI).not.toMatch(/std::sto[if]\(/);
    expect(JNI).not.toMatch(/Fill\w+Opts/);
    // The parse runs once, in the shared resolve both bridges call.
    expect(JNI).toContain('ResolveSttInit(');
    expect(INIT_CPP).toContain('ParseSttModelOptions');
    expect(KOTLIN).not.toMatch(
      /stringOptionsMap|getDouble\(key\)\.toString\(\)/
    );
    expect(KOTLIN).not.toMatch(
      /normalizeQwen3HotwordsCsv|validateHotwordsFile|supportsHotwords/
    );
    // Android: no key list in the generic converter, and an array or map is forwarded as an
    // unsupported entry (not dropped) so the shared parse rejects it like iOS.
    expect(KOTLIN_WIRE).toContain('UnsupportedOptionValue');
    expect(KOTLIN_WIRE).not.toMatch(/"(seed|tailPaddings|maxNewTokens)"/);
    // iOS: a generic dictionary conversion, no per-key reads.
    expect(IOS).toContain('ResolveSttInit(');
    expect(IOS).not.toMatch(
      /\[@"(seed|tailPaddings|maxNewTokens|temperature)"\]/
    );
  });
});
