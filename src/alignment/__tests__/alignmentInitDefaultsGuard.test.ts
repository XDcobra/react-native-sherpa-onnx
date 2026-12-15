/**
 * The alignment init defaults the TS docs state (types.ts) and the docs page (alignment-offline.md)
 * equal the shared C++ defaults (sherpa-onnx-alignment-init-defaults.h), which both bridges use. A
 * default changed on one side only fails here instead of drifting again, and no bridge (Kotlin,
 * ObjC++, the JNI file, the TS bridge builder) keeps an init literal, a clamp, an instance map, an
 * executor or an instance code of its own. The alignment engine owns its session in the native
 * engine registry: there is no process-wide session cache.
 */
import { existsSync, readFileSync, readdirSync } from 'fs';
import { join } from 'path';
import {
  expectInitBridgeKeysMatch,
  expectInitDefaultsMatch,
} from '../../../test/jest/initDefaultsGuard';

const ROOT = join(__dirname, '..', '..', '..');
const read = (p: string) => readFileSync(join(ROOT, p), 'utf8');
const strip = (src: string) => src.replace(/\/\/[^\n]*|\/\*[\s\S]*?\*\//g, '');

const HEADER =
  'android/src/main/cpp/alignment/sherpa-onnx-alignment-init-defaults.h';
const ROWS = 'android/src/main/cpp/alignment/sherpa-onnx-alignment-init.h';
const IOS = 'ios/alignment/bridge/SherpaOnnx+Alignment.mm';
const HEADING = '### `createAlignment(options?)`';
const DOC = { path: 'docs/alignment-offline.md', heading: HEADING };

describe('alignment init defaults: TS docs equal the C++ defaults', () => {
  const keyMap = { numThreads: 'kNumThreads', provider: 'kProvider' };

  it('the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/alignment/types.ts',
      docSection: DOC,
      keyMap,
    });
  });

  it('numThreads defaults to 0 (the ONNX Runtime default), not to the 1 of the other engines', () => {
    expect(read(HEADER)).toMatch(/kNumThreads\s*=\s*0;/);
  });

  it('the guard reports a drift', () => {
    expect(() =>
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/alignment/types.ts',
        docSection: DOC,
        keyMap: { numThreads: 'kProvider' },
      })
    ).toThrow(/numThreads/);
  });
});

describe('alignment init: the option keys are one set', () => {
  const sorted = (keys: string[]) => [...new Set(keys)].sort();

  it('the codegen spec type, the native rows and the iOS dictionary conversion agree', () => {
    expectInitBridgeKeysMatch({
      codegenSpec: {
        path: 'src/NativeSherpaOnnx.ts',
        typeName: 'AlignmentInitBridgeOptions',
      },
      rows: { path: ROWS, tableName: 'kAlignmentInitRows' },
      ios: { path: IOS, method: 'initializeAlignment', dictionary: true },
    });
    expect(() =>
      expectInitBridgeKeysMatch({
        codegenSpec: {
          path: 'src/NativeSherpaOnnx.ts',
          typeName: 'StreamingSttInitBridgeOptions',
        },
        rows: { path: ROWS, tableName: 'kAlignmentInitRows' },
        ios: { path: IOS, method: 'initializeAlignment', dictionary: true },
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
  });

  it('the TS builder only sends keys the native rows name', () => {
    const rows = read(ROWS);
    const at = rows.indexOf('kAlignmentInitRows[] = {');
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
    expect(sorted(rowKeys)).toEqual(['numThreads', 'provider']);
    const builder = strip(read('src/alignment/alignmentNativeBridge.ts'));
    for (const key of rowKeys) expect(builder).toContain(key);
  });

  it('the shape table of the bridge options has the same keys as the spec type', () => {
    const shape = read('src/nativeBridge/initShapes.ts');
    const at = shape.indexOf('export const ALIGNMENT_INIT_SHAPE');
    const keys = [
      ...shape.slice(at, shape.indexOf('};', at)).matchAll(/^\s+(\w+):/gm),
    ].map((m) => m[1]!);
    const spec = read('src/NativeSherpaOnnx.ts');
    const typeAt = spec.indexOf('export type AlignmentInitBridgeOptions = {');
    const body = strip(spec.slice(typeAt, spec.indexOf('\n};', typeAt)));
    expect(keys.sort()).toEqual(
      [...body.matchAll(/^\s+(\w+)\??:/gm)].map((m) => m[1]!).sort()
    );
  });
});

describe('alignment init: the bridges only convert', () => {
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/alignment/facade/SherpaOnnxAlignmentHelper.kt'
  );
  const module = read(
    'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt'
  );
  const jni = read(
    'android/src/main/cpp/jni/alignment/sherpa-onnx-alignment-jni.cpp'
  );
  const ios = read(IOS);
  const iosUtils = `${read(
    'ios/alignment/core/AlignmentBridgeUtils.mm'
  )}\n${read('ios/alignment/core/AlignmentBridgeUtils.h')}`;
  const ts = read('src/alignment/alignmentNativeBridge.ts');
  const engineTs = read('src/alignment/engine.ts');

  const cppFiles = (dir: string): string[] =>
    readdirSync(join(ROOT, dir), { recursive: true })
      .map(String)
      .filter((f) => /\.(cpp|hpp|h|mm)$/.test(f))
      .map((f) => `${dir}/${f}`);

  it('the process-wide session registry, the Kotlin instance map and executor and the init scalar parsers are gone', () => {
    const native = [
      ...cppFiles('android/src/main/cpp/alignment'),
      ...cppFiles('android/src/main/cpp/jni/alignment'),
      ...cppFiles('ios/alignment'),
    ]
      .map(read)
      .join('\n');
    expect(native).not.toMatch(/CtcAlignmentSessionRegistry/);
    expect(kotlin).not.toMatch(
      /ConcurrentHashMap|newSingleThreadExecutor|ExecutorService|runOnInstance|shutDown|instances\[/
    );
    expect(kotlin).not.toMatch(/nativeCreateAlignment|nativeDestroyAlignment/);
    expect(
      read(
        'android/src/main/java/com/sherpaonnx/alignment/core/AlignmentOptionParsers.kt'
      )
    ).not.toMatch(
      /parseAlignmentNumThreads|parseAlignmentProvider|parseOptionalString/
    );
    expect(iosUtils).not.toMatch(
      /ParseAlignmentNumThreads|ParseAlignmentProvider|ParseAlignmentModelPath|ParseAlignmentVocabPath/
    );
    expect(ios).not.toMatch(
      /SherpaAlignmentModuleState|AcquireAlignmentSession/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals = /coerceAtLeast|MAX\(1|"cpu"|numThreads[^\n]*\b(0|1|2|4)\b/;
    expect(
      strip(
        kotlin.slice(
          kotlin.indexOf('fun initializeAlignment('),
          kotlin.indexOf('fun destroyAlignment(')
        )
      )
    ).not.toMatch(literals);
    expect(
      strip(
        ios.slice(
          ios.indexOf('- (void)initializeAlignment:'),
          ios.indexOf('- (void)destroyAlignment:')
        )
      )
    ).not.toMatch(literals);
    expect(strip(ts)).not.toMatch(/numThreads[^\n]*\b[0-9]+\b|'cpu'/);
    expect(strip(engineTs)).not.toMatch(/numThreads/);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call', () => {
    expect(kotlin).toContain('typedOptionMap(options)');
    expect(kotlin).toMatch(
      /private external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,\s*quiesce: Runnable,\s*\)/
    );
  });

  it('iOS and Android resolve through the same C++ entry, and the init paths run no detection of their own', () => {
    expect(ios).toContain('ResolveAlignmentInit(');
    expect(jni).toContain('sherpaonnx::ResolveAlignmentInit');
    const initIos = ios.slice(
      ios.indexOf('- (void)initializeAlignment:'),
      ios.indexOf('- (void)destroyAlignment:')
    );
    const initJni = jni.slice(
      jni.indexOf('nativeInitialize('),
      jni.indexOf('nativeCheckInstance(')
    );
    expect(`${initIos}\n${initJni}`).not.toContain('DetectAlignmentModel(');
    expect(
      read('android/src/main/cpp/alignment/sherpa-onnx-alignment-init.cpp')
    ).toMatch(/DetectAlignmentModel\([\s\S]*?envelope\.quantization/);
  });

  it('createAlignment makes one native init call and no detect call before it', () => {
    expect(strip(ts)).not.toMatch(/detectAlignmentModel/);
    expect(strip(engineTs)).not.toMatch(/detectAlignmentModel/);
    expect(strip(engineTs)).toContain('buildAlignmentInitBridgeOptions(');
    expect(ts).toContain('quantization');
  });

  it('matches Kotlin whitespace including non-breaking spaces and excluding NEL', () => {
    const set = ios.match(
      /whitespace = \[NSCharacterSet characterSetWithCharactersInString:([^;]+)\];/
    );
    const points = [
      ...set![1]!.matchAll(/\\(?:x([0-9A-F]{2})|u([0-9A-F]{4}))/g),
    ].map((m) => parseInt(m[1] ?? m[2]!, 16));
    // JVM whitespace and space characters are the Unicode separators plus these controls.
    const expected = Array.from({ length: 65536 }, (_, n) => n).filter(
      (n) =>
        (n >= 9 && n <= 13) ||
        (n >= 28 && n <= 31) ||
        /\p{Z}/u.test(String.fromCharCode(n))
    );
    expect(points).toEqual(expected);
  });

  it('validates trimmed buffer ids after the engine, in audio, text, output order', () => {
    const iosRun = ios.slice(ios.indexOf('- (void)alignOfflineTextToAudio:'));
    const androidRun = kotlin.slice(
      kotlin.indexOf('fun alignOfflineTextToAudio(')
    );
    for (const id of [
      'audioInBufferId',
      'textInBufferId',
      'segmentOutBufferId',
    ]) {
      expect(iosRun).toContain(
        `[${id} stringByTrimmingCharactersInSet:whitespace]`
      );
      expect(androidRun).toContain(`${id}.trim()`);
    }
    for (const run of [iosRun, androidRun]) {
      const audio = run.indexOf('audioInBufferId is required');
      const text = run.indexOf('textInBufferId is required');
      const output = run.indexOf('segmentOutBufferId is required');
      const engine = run.indexOf(
        run === iosRun ? 'AcquireAlignmentOrReject(' : 'nativeCheckInstance('
      );
      expect(engine).toBeGreaterThanOrEqual(0);
      expect(audio).toBeGreaterThan(engine);
      expect(text).toBeGreaterThan(audio);
      expect(output).toBeGreaterThan(text);
    }
  });

  it('every use goes through the native lease registry; destroy is deferred-free and never queued behind a run', () => {
    expect(ios).toMatch(/SoReinitGuarded\(\s*AlignmentEngines\(\),/);
    expect(ios).toMatch(/SoRemoveOrReject\([^;]*?\bAlignmentEngines\(\),/);
    expect(ios).toContain('AlignmentEngines().acquire(');
    expect(ios).toContain('SoShutdownEngines("Alignment", AlignmentEngines())');
    expect(jni).toContain('JniInitializeEngine<');
    expect(jni).toContain('JniUnloadEngine(env, g_alignment');
    expect(jni).toContain('JniShutdownAll(ALIGNMENT_JNI_TAG, g_alignment)');
    expect(module).toMatch(
      /runOffModuleThread\("alignment:\$instanceId", promise, "ALIGNMENT_DESTROY_FAILED"/
    );
    expect(module).toMatch(
      /runOffModuleInit\("alignment:\$instanceId", promise, "ALIGNMENT_INIT_FAILED"/
    );
    // The accurate / forced CTC / offline runs are on the instance's run chain.
    for (const fn of [
      'alignOfflineTextToAudio',
      'alignAccurateForcedCtcFromPcm',
      'alignAccurateFromPcm',
    ]) {
      const at = module.indexOf(`override fun ${fn}(`);
      const body = module.slice(at, module.indexOf('\n  }\n', at));
      expect(body).toMatch(/runOffModuleRun\("alignment:\$instanceId"/);
      expect(body).toContain(`alignmentHelper.${fn}(`);
    }
  });

  it('every run takes its lease before it reads a buffer (the instance first)', () => {
    for (const name of [
      'nativeAlignProportional',
      'nativeAlignEstimated',
      'nativeAlignAccurateFromBuffer',
      'nativeAlignAccurateForcedCtcFromBuffer',
    ]) {
      const at = jni.indexOf(`_${name}(`);
      expect(at).toBeGreaterThan(0);
      const body = jni.slice(at, jni.indexOf('\nJNIEXPORT', at + 1));
      expect(body.indexOf('AcquireOrThrow(env, jInstanceId)')).toBeGreaterThan(
        0
      );
      expect(body.indexOf('AcquireOrThrow(env, jInstanceId)')).toBeLessThan(
        Math.max(
          body.indexOf('ResolveAlignText('),
          body.indexOf('AcquireAlignAudio(')
        )
      );
    }
    // The accurate paths ask the engine for its session: ALIGNMENT_MODEL_MISSING without a model.
    expect(jni.match(/RequireSession\(\)/g)?.length).toBe(2);
    expect(ios.match(/RequireSession\(\)/g)?.length).toBeGreaterThanOrEqual(3);
    expect(
      existsSync(
        join(ROOT, 'android/src/main/cpp/alignment/alignment-engine.h')
      )
    ).toBe(true);
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const codes =
      /ALIGNMENT_(INVALID_ARGUMENT|INIT_FAILED|OUT_OF_MEMORY|PROVIDER_FAILED|INSTANCE_BUSY|INSTANCE_NOT_FOUND|DESTROYED|OPTIONS_INVALID)\b/;
    const initIos = ios.slice(
      ios.indexOf('- (void)initializeAlignment:'),
      ios.indexOf('- (void)alignOfflineTextToAudio:')
    );
    const jniInit = jni.slice(
      jni.indexOf('nativeInitialize('),
      jni.indexOf('nativeAlignProportional(')
    );
    expect(strip(jniInit)).not.toMatch(codes);
    expect(strip(initIos)).not.toMatch(codes);
    expect(read(ROWS)).toMatch(/kAlignmentCodes\{/);
    // `ALIGNMENT_DESTROYED` is the JS-side use-after-destroy code (engine lifecycle), never native.
    expect(read('src/alignment/customConfig.ts')).toMatch(
      /DESTROYED: 'ALIGNMENT_DESTROYED'/
    );
    expect(read('src/alignment/customConfig.ts')).not.toMatch(
      /ALIGNMENT_OPTIONS_INVALID/
    );
  });
});
