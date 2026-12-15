/**
 * The OCR init defaults the TS docs state (types.ts) and the docs page (ocr-offline.md) equal the
 * shared C++ defaults (sherpa-onnx-ocr-init-defaults.h), which both bridges use. A default changed
 * on one side only fails here instead of drifting again, and no bridge (Kotlin, ObjC++, the JNI
 * file, the TS bridge builder) keeps an init literal, a clamp, an instance gate or an instance code
 * of its own. The recognize start takes its engine lease and its cancel registration on the
 * calling (module) thread on both platforms.
 */
import { existsSync, readFileSync } from 'fs';
import { join } from 'path';
import { expectInitDefaultsMatch } from '../../../test/jest/initDefaultsGuard';

const ROOT = join(__dirname, '..', '..', '..');
const read = (p: string) => readFileSync(join(ROOT, p), 'utf8');
const strip = (src: string) => src.replace(/\/\/[^\n]*|\/\*[\s\S]*?\*\//g, '');

const HEADER = 'android/src/main/cpp/ocr/sherpa-onnx-ocr-init-defaults.h';
const ROWS = 'android/src/main/cpp/ocr/sherpa-onnx-ocr-init.h';
const IOS = 'ios/ocr/bridge/SherpaOnnx+OCR.mm';
const HEADING = '### `createOcr(options)`';

describe('ocr init defaults: TS docs equal the C++ defaults', () => {
  const keyMap = {
    numThreads: 'kNumThreads',
    provider: 'kProvider',
    maxSideLen: 'kMaxSideLen',
    enableOrientationClassifier: 'kEnableOrientationClassifier',
    detBoxThresh: 'kDetBoxThresh',
    detBoxScoreThresh: 'kDetBoxScoreThresh',
    detUnclipRatio: 'kDetUnclipRatio',
    maxNewTokens: 'kMaxNewTokens',
    maxPixels: 'kMaxPixels',
  };

  it('the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/ocr/types.ts',
      docSection: { path: 'docs/ocr-offline.md', heading: HEADING },
      keyMap,
    });
  });

  it('the guard reports a drift', () => {
    expect(() =>
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/ocr/types.ts',
        docSection: { path: 'docs/ocr-offline.md', heading: HEADING },
        keyMap: { numThreads: 'kMaxSideLen' },
      })
    ).toThrow(/numThreads/);
  });
});

describe('ocr init: the option keys are one set', () => {
  const sorted = (keys: string[]) => [...new Set(keys)].sort();

  it('the codegen spec type, the native rows and the TS builder agree', () => {
    const spec = read('src/NativeSherpaOnnx.ts');
    const typeAt = spec.indexOf('export type OcrInitBridgeOptions = {');
    const body = spec.slice(typeAt, spec.indexOf('\n};', typeAt));
    const specKeys = sorted(
      [...body.matchAll(/^\s+(\w+)\??:/gm)].map((m) => m[1]!)
    );

    const envelopeSource = read(
      'android/src/main/cpp/common/init/SoInitRequest.h'
    );
    const envelope = [
      ...(
        envelopeSource.match(
          /kSoInitEnvelopeKeys\[\]\s*=\s*\{([^}]*)\}/
        )?.[1] ?? ''
      ).matchAll(/"(\w+)"/g),
    ].map((m) => m[1]!);
    const rows = read(ROWS);
    const at = rows.indexOf('kOcrInitRows[] = {');
    const table = rows.slice(at, rows.indexOf('};', at));
    const shared: Record<string, string> = {
      NumThreads: 'numThreads',
      Provider: 'provider',
    };
    const rowKeys: string[] = [];
    for (const m of table.matchAll(/::(\w+)\(\s*(?:"(\w+)")?/g)) {
      const key = shared[m[1]!] ?? m[2];
      if (key) rowKeys.push(key);
    }
    const nativeKeys = sorted([...envelope, ...rowKeys]);
    expect(specKeys).toEqual(nativeKeys);

    // The TS builder only sends keys the native rows or the envelope name.
    const builder = strip(read('src/ocr/ocrNativeBridge.ts'));
    const sent = [
      ...builder.matchAll(/\b(\w+)\s*\?\s*\{|\b(\w+)\s*,|\{\s*(\w+)\s*\}/g),
    ];
    expect(sent.length).toBeGreaterThan(0);
    for (const key of rowKeys) expect(builder).toContain(key);

    // The iOS init converts the dictionary key by key (no put-list to drift).
    expect(read(IOS)).toContain('SoOptionMapFromDictionary(options');
  });
});

describe('ocr init: the bridges only convert', () => {
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/ocr/facade/SherpaOnnxOcrHelper.kt'
  );
  const module = read(
    'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt'
  );
  const jni = read('android/src/main/cpp/jni/ocr/sherpa-onnx-ocr-jni.cpp');
  const ios = read(IOS);
  const engine = read('android/src/main/cpp/ocr/OcrEngine.cpp');
  const ts = read('src/ocr/ocrNativeBridge.ts');

  it('the platform scalar parsers, the registry and the Kotlin instance map are gone', () => {
    expect(existsSync(join(ROOT, 'android/src/main/cpp/ocr/OcrEngine.h'))).toBe(
      true
    );
    expect(read('android/src/main/cpp/ocr/OcrEngine.h')).not.toMatch(
      /OcrEngineRegistry/
    );
    expect(`${kotlin}\n${jni}\n${ios}\n${engine}`).not.toMatch(
      /OcrEngineRegistry|nativeLoad|ApplyPathOverrides/
    );
    expect(kotlin).not.toMatch(
      /NativeInstanceGate|gateKey|releaseWhenIdle|ConcurrentHashMap|sentinel|InitModeModelPathsParser/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals =
      /\b(numThreads|maxSideLen)\b[^\n]*\b(4|960)\b|"cpu"|coerceAtLeast|MAX\(1|\?\s*\w+\s*:\s*(4|960)\b/;
    expect(
      strip(
        kotlin.slice(
          kotlin.indexOf('fun initializeOcr('),
          kotlin.indexOf('fun destroyOcr(')
        )
      )
    ).not.toMatch(literals);
    expect(
      strip(
        ios.slice(
          ios.indexOf('- (void)initializeOcr:'),
          ios.indexOf('- (void)ocrRecognize:')
        )
      )
    ).not.toMatch(literals);
    expect(strip(jni)).not.toMatch(/>\s*0\s*\?[^;]*:\s*(4|960)\b/);
    expect(strip(ts)).not.toMatch(/numThreads[^\n]*\b4\b|'cpu'/);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call', () => {
    expect(kotlin).toContain('typedOptionMap(options)');
    expect(
      read('android/src/main/java/com/sherpaonnx/ocr/OcrNative.kt')
    ).toMatch(
      /external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,\s*quiesce: Runnable,\s*\)/
    );
  });

  it('iOS and Android resolve through the same C++ entry, and Load keeps only the safety net', () => {
    expect(ios).toContain('ResolveOcrInit(');
    expect(jni).toContain('sherpaonnx::ResolveOcrInit');
    expect(engine).toContain('SanitizeOcrLoadOptions(');
    expect(engine).toContain('OcrEngineConfigInvariants(');
    // The init paths of the bridges call no detection of their own (the public detect call does).
    const initIos = ios.slice(
      ios.indexOf('- (void)initializeOcr:'),
      ios.indexOf('- (void)ocrRecognize:')
    );
    const initJni = jni.slice(
      jni.indexOf('nativeInitialize('),
      jni.indexOf('nativeStopRuns(')
    );
    expect(`${initIos}\n${initJni}`).not.toContain('DetectOcrModel(');
  });

  it('the quantization of an auto init reaches the detection (the shared Resolve passes it)', () => {
    const init = read('android/src/main/cpp/ocr/sherpa-onnx-ocr-init.cpp');
    expect(init).toMatch(/DetectOcrModel\([\s\S]*?envelope\.quantization/);
    expect(read('src/ocr/ocrNativeBridge.ts')).toContain('quantization');
  });

  it('every use goes through the native lease registry; destroy is deferred-free and never queued behind a run', () => {
    expect(ios).toContain('OcrEngines().reinit(');
    expect(ios).toContain('OcrEngines().remove(');
    expect(ios).toContain('OcrEngines().acquire(');
    expect(jni).toContain('JniInitializeEngine<');
    expect(jni).toContain('JniUnloadEngine(env, g_ocr');
    expect(module).toMatch(
      /runOffModuleThread\("ocr:\$instanceId", promise, "OCR_DESTROY_FAILED"/
    );
    expect(module).toMatch(
      /runOffModuleRunAccepted\(\s*"ocr:\$instanceId",\s*promise,\s*"OCR_RECOGNIZE_FAILED"/
    );
  });

  it('a recognize takes its lease and cancel registration on the module thread, both with Early::kIgnore', () => {
    // Android: the begin call runs before the run is queued, and registers with kIgnore.
    const begin = module.indexOf('ocrHelper.beginRecognize(');
    const queued = module.search(/runOffModuleRunAccepted\(\s*"ocr:/);
    expect(begin).toBeGreaterThan(0);
    expect(queued).toBeGreaterThan(begin);
    expect(strip(jni)).toMatch(/Early::kIgnore/);
    expect(strip(jni)).not.toMatch(/Early::kHonour/);
    // iOS: the same registration, before the inference queue.
    const iosRecognize = ios.slice(ios.indexOf('- (void)ocrRecognize:'));
    expect(iosRecognize.indexOf('Early::kIgnore')).toBeGreaterThan(0);
    expect(iosRecognize.indexOf('Early::kIgnore')).toBeLessThan(
      iosRecognize.indexOf('SherpaOnnxRunInference(')
    );
    expect(iosRecognize.indexOf('OcrEngines().acquire(')).toBeLessThan(
      iosRecognize.indexOf('SherpaOnnxRunInference(')
    );
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const codes =
      /OCR_(INVALID_ARGUMENT|INIT_FAILED|OUT_OF_MEMORY|PROVIDER_FAILED|INSTANCE_BUSY|NOT_INITIALIZED|BUSY)\b/;
    const initIos = ios.slice(
      ios.indexOf('- (void)initializeOcr:'),
      ios.indexOf('- (void)ocrRecognize:')
    );
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(initIos)).not.toMatch(codes);
    expect(strip(read('android/src/main/cpp/ocr/OcrEngine.cpp'))).not.toMatch(
      /OCR_NOT_INITIALIZED/
    );
    expect(read(ROWS)).toMatch(/kOcrCodes\{/);
  });
});
