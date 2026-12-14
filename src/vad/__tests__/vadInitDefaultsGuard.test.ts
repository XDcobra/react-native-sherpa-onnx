/**
 * The VAD init defaults the TS docs state (types.ts) and the docs page (vad-streaming.md) equal
 * the shared C++ defaults (sherpa-onnx-vad-init-defaults.h), which both bridges use. A default
 * changed on one side only fails here instead of drifting again, and no bridge (Kotlin, ObjC++,
 * the TS bridge builder) keeps an init literal or a parser of its own.
 */
import { existsSync, readFileSync } from 'fs';
import { join } from 'path';

const ROOT = join(__dirname, '..', '..', '..');
const read = (p: string) => readFileSync(join(ROOT, p), 'utf8');

const HEADER = read('android/src/main/cpp/vad/sherpa-onnx-vad-init-defaults.h');
const TYPES = read('src/vad/types.ts');
const DOC = read('docs/vad-streaming.md');

function headerConst(name: string): string {
  const m = HEADER.match(new RegExp(`${name}\\s*=\\s*([^;]+);`));
  expect(m).not.toBeNull();
  return (m as RegExpMatchArray)[1]!.trim().replace(/f$/, '').replace(/"/g, '');
}

/** The doc comment right above `name?:` in a TS source. */
function docOf(source: string, name: string): string {
  const at = source.search(new RegExp(`^\\s+${name}\\??:`, 'm'));
  expect(at).toBeGreaterThan(-1);
  const start = source.lastIndexOf('/**', at);
  return source.slice(start, at);
}

function docDefault(name: string): string {
  const m = docOf(TYPES, name).match(/Default:\s*([\w.]+)/);
  expect(m).not.toBeNull();
  return (m as RegExpMatchArray)[1]!;
}

describe('VAD init defaults: TS docs equal the C++ defaults', () => {
  it('the scalar defaults', () => {
    expect(docDefault('sampleRate')).toBe(headerConst('kSampleRate'));
    expect(docDefault('numThreads')).toBe(headerConst('kNumThreads'));
    expect(docDefault('debug')).toBe(headerConst('kDebug'));
    expect(docDefault('scoreThreshold')).toBe(headerConst('kThreshold'));
    expect(docDefault('minSpeechDurationMs')).toBe(
      headerConst('kMinSpeechDurationMs')
    );
    expect(docDefault('minSilenceDurationMs')).toBe(
      headerConst('kMinSilenceDurationMs')
    );
    expect(docDefault('maxSpeechDurationMs')).toBe(
      headerConst('kMaxSpeechDurationMs')
    );
    expect(docOf(TYPES, 'provider')).toContain(
      `(default \`'${headerConst('kProvider')}'\``
    );
  });

  it('the window default of each model type', () => {
    const doc = docOf(TYPES, 'windowSize');
    expect(doc).toContain(`${headerConst('kWindowSizeSilero')} for silero_vad`);
    expect(doc).toContain(`${headerConst('kWindowSizeTen')} for ten_vad`);
  });

  it('the docs page states the same defaults', () => {
    const section = DOC.slice(DOC.indexOf('### `createStreamingVad(options)`'));
    const row = (re: RegExp) => {
      const m = section.match(re);
      expect(m).not.toBeNull();
      return (m as RegExpMatchArray)[1]!;
    };
    expect(row(/`sampleRate`[^\n]*?default (\d+)/i)).toBe(
      headerConst('kSampleRate')
    );
    expect(row(/`scoreThreshold`[^\n]*?default ([\d.]+)/i)).toBe(
      headerConst('kThreshold')
    );
    expect(row(/`minSpeechDurationMs`[^\n]*?default (\d+)/i)).toBe(
      headerConst('kMinSpeechDurationMs')
    );
    expect(row(/`minSilenceDurationMs`[^\n]*?default (\d+)/i)).toBe(
      headerConst('kMinSilenceDurationMs')
    );
    expect(row(/`maxSpeechDurationMs`[^\n]*?default (\d+)/i)).toBe(
      headerConst('kMaxSpeechDurationMs')
    );
    expect(row(/`windowSize`[^\n]*?\b(\d+) for `silero_vad`/i)).toBe(
      headerConst('kWindowSizeSilero')
    );
    expect(row(/`windowSize`[^\n]*?\b(\d+) for `ten_vad`/i)).toBe(
      headerConst('kWindowSizeTen')
    );
  });
});

describe('VAD init: the bridges only convert', () => {
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/vad/facade/SherpaOnnxVadHelper.kt'
  );
  const models = read(
    'android/src/main/java/com/sherpaonnx/vad/core/VadModels.kt'
  );
  const ios = read('ios/vad/bridge/SherpaOnnx+VAD.mm');
  const bridgeTs = read('src/vad/vadNativeBridge.ts');

  it('the Kotlin parser and the platform scalar parsers are gone', () => {
    expect(
      existsSync(
        join(
          ROOT,
          'android/src/main/java/com/sherpaonnx/vad/config/VadInitOptionsParser.kt'
        )
      )
    ).toBe(false);
    expect(ios).not.toMatch(
      /ApplyVadInitScalars|ReadVadInitScalars|VadInitScalars|VadInstanceState|ParseVadModelTypeFromString/
    );
    expect(kotlin).not.toMatch(
      /VadInitOptionsParser|withRuntimeOverrides|defaultRuntimeOptions|nativeDetectVadModel\(modelDir, null/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals = /\b(0\.5|250|5000|512|256|16000)\b|MAX\(1|llround/;
    // The Kotlin pipeline start keeps its own live-run chunkSize default (512), not an init one.
    const kotlinInit = kotlin.slice(
      kotlin.indexOf('fun initializeVad('),
      kotlin.indexOf('fun startVadPipeline(')
    );
    expect(kotlinInit).not.toMatch(literals);
    expect(models).not.toMatch(literals);
    const iosInit = ios.slice(
      ios.indexOf('- (void)initializeVad:'),
      ios.indexOf('- (void)startVadPipeline:')
    );
    expect(iosInit).not.toMatch(literals);
    expect(bridgeTs).not.toMatch(literals);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call', () => {
    expect(kotlin).toContain('typedOptionMap(options)');
    expect(kotlin).toMatch(
      /private external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,\s*\)/
    );
    // One init call: the detection is not a separate native call of the init.
    expect(kotlin).not.toMatch(/initializeVadAuto|initializeVadCustom/);
  });

  it('iOS and Android resolve through the same C++ entry', () => {
    expect(ios).toContain('ResolveVadInit(');
    expect(
      read('android/src/main/cpp/jni/vad/sherpa-onnx-vad-jni.cpp')
    ).toContain('ResolveVadInit(');
  });

  it('re-init releases first and leaves the id uninitialized (one registry helper)', () => {
    expect(ios).toContain('g_vad_engines.reinit(');
    expect(
      read('android/src/main/cpp/jni/vad/sherpa-onnx-vad-jni.cpp')
    ).toContain('g_vad.reinit(');
  });
});
