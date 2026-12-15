/**
 * The language identification init defaults the TS docs state (types.ts) and the docs page
 * (language-identification-offline.md) equal the shared C++ defaults
 * (sherpa-onnx-language-id-init-defaults.h), which both bridges use. A default changed on one side
 * only fails here instead of drifting again, and no bridge (Kotlin, ObjC++, the TS bridge builder)
 * keeps an init literal, a parser, an instance gate or an instance code of its own.
 */
import { existsSync, readFileSync } from 'fs';
import { join } from 'path';
import {
  bannedInstanceState,
  expectInitBridgeKeysMatch,
  expectInitDefaultsMatch,
} from '../../../test/jest/initDefaultsGuard';

const ROOT = join(__dirname, '..', '..', '..');
const read = (p: string) => readFileSync(join(ROOT, p), 'utf8');
const strip = (src: string) => src.replace(/\/\/[^\n]*|\/\*[\s\S]*?\*\//g, '');

const HEADER =
  'android/src/main/cpp/slid/sherpa-onnx-language-id-init-defaults.h';
const ROWS = 'android/src/main/cpp/slid/sherpa-onnx-language-id-init.h';
const IOS = 'ios/slid/bridge/SherpaOnnx+LanguageIdOffline.mm';
const HEADING = '### `createLanguageId(options)`';

describe('language id init defaults: TS docs equal the C++ defaults', () => {
  it('the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/language-identification/types.ts',
      docSection: {
        path: 'docs/language-identification-offline.md',
        heading: HEADING,
      },
      keyMap: {
        tailPaddings: 'kTailPaddings',
        numThreads: 'kNumThreads',
        provider: 'kProvider',
        debug: 'kDebug',
      },
    });
  });

  it('the codegen spec, the iOS put-list and the native option keys are one set', () => {
    expectInitBridgeKeysMatch({
      codegenSpec: {
        path: 'src/NativeSherpaOnnx.ts',
        typeName: 'LanguageIdInitBridgeOptions',
      },
      rows: { path: ROWS, tableName: 'kLanguageIdInitRows' },
      ios: { path: IOS, method: 'initializeLanguageId' },
    });
  });

  it('the guards report a drift', () => {
    expect(() =>
      expectInitBridgeKeysMatch({
        codegenSpec: {
          path: 'src/NativeSherpaOnnx.ts',
          typeName: 'StreamingSttInitBridgeOptions',
        },
        rows: { path: ROWS, tableName: 'kLanguageIdInitRows' },
        ios: { path: IOS, method: 'initializeLanguageId' },
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/language-identification/types.ts',
        docSection: {
          path: 'docs/language-identification-offline.md',
          heading: HEADING,
        },
        keyMap: { numThreads: 'kProvider' },
      })
    ).toThrow(/numThreads/);
  });
});

describe('language id init: the bridges only convert', () => {
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/slid/facade/SherpaOnnxLanguageIdHelper.kt'
  );
  const liveKotlin = read(
    'android/src/main/java/com/sherpaonnx/slid/facade/SherpaOnnxLanguageIdLivePipelineHelper.kt'
  );
  const worker = read(
    'android/src/main/java/com/sherpaonnx/slid/pipeline/SlidOfflineLivePipelineWorker.kt'
  );
  const jni = read('android/src/main/cpp/jni/slid/sherpa-onnx-slid-jni.cpp');
  const ios = read(IOS);
  const iosLive = read('ios/slid/bridge/SherpaOnnx+LanguageIdLive.mm');
  const iosWorker = read('ios/slid/pipeline/SlidOfflineLivePipelineWorker.mm');
  const ts = read('src/language-identification/languageIdNativeBridge.ts');

  it('the platform scalar parsers, state maps and the Kotlin instance mirror are gone', () => {
    expect(
      existsSync(
        join(
          ROOT,
          'android/src/main/java/com/sherpaonnx/slid/core/LanguageIdInstances.kt'
        )
      )
    ).toBe(false);
    expect(
      existsSync(join(ROOT, 'ios/slid/core/LanguageIdBridgeState.mm'))
    ).toBe(false);
    expect(`${ios}\n${iosLive}\n${iosWorker}`).not.toMatch(
      /LanguageIdInstanceState|LookupLanguageId|RemoveLanguageId|g_language_id/
    );
    expect(kotlin).not.toMatch(
      /nativeHasInstance|LanguageIdInstance\b|getInstance\(/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals =
      /\bnumThreads\b[^\n]*\b1\b|"cpu"|coerceAtLeast|MAX\(1|tailPaddings[^\n]*-1/;
    expect(
      strip(
        kotlin.slice(
          kotlin.indexOf('fun initializeLanguageId('),
          kotlin.indexOf('private fun computeLang(')
        )
      )
    ).not.toMatch(literals);
    expect(
      strip(
        ios.slice(
          ios.indexOf('- (void)initializeLanguageId:'),
          ios.indexOf('- (void)identifyLanguageOffline:')
        )
      )
    ).not.toMatch(literals);
    expect(strip(ts)).not.toMatch(/numThreads[^\n]*\b1\b|'cpu'/);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call', () => {
    expect(kotlin).toContain('typedOptionMap(options)');
    expect(kotlin).toMatch(
      /private external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,\s*quiesce: Runnable,\s*\)/
    );
  });

  it('iOS and Android resolve through the same C++ entry', () => {
    expect(ios).toContain('ResolveLanguageIdInit(');
    expect(jni).toContain('sherpaonnx::ResolveLanguageIdInit');
  });

  it('the quantization of an auto init reaches the detection (the shared Resolve passes it)', () => {
    const init = read(
      'android/src/main/cpp/slid/sherpa-onnx-language-id-init.cpp'
    );
    expect(init).toMatch(/DetectLanguageIdModel\([^;]*envelope\.quantization/);
    expect(`${ios}\n${jni}`).not.toContain('DetectLanguageIdModel(');
    expect(ts).toContain('quantization');
  });

  it('every use goes through the native lease registry; no Kotlin gate, no Kotlin instance map', () => {
    expect(ios).toMatch(/SoReinitGuarded\(\s*SlidEngines\(\),/);
    expect(ios).toMatch(/SoRemoveOrReject\([^;]*?\bSlidEngines\(\),/);
    expect(iosLive).toContain('SlidEngines().acquire(');
    expect(jni).toContain('JniInitializeEngine<');
    expect(jni).toContain('JniUnloadEngine(env, g_slid');
    expect(`${kotlin}\n${liveKotlin}\n${worker}`).not.toMatch(
      bannedInstanceState(/ConcurrentHashMap|InstanceSerialRunner/)
    );
  });

  it('a worker ends quietly as stopped when its engine is destroyed or re-initialized', () => {
    expect(worker).toMatch(/override fun isEngineGone/);
    expect(iosWorker).toContain('engine_');
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const codes =
      /LANGUAGE_ID_(INVALID_ARGUMENT|INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|INSTANCE_NOT_FOUND|NOT_INITIALIZED)/;
    const initIos = ios.slice(
      ios.indexOf('- (void)initializeLanguageId:'),
      ios.indexOf('- (void)identifyLanguageOffline:')
    );
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(initIos)).not.toMatch(codes);
    expect(strip(iosLive)).not.toMatch(
      /LANGUAGE_ID_(NOT_INITIALIZED|INSTANCE_NOT_FOUND)/
    );
    expect(read(ROWS)).toMatch(/kLanguageIdCodes\{/);
  });
});
