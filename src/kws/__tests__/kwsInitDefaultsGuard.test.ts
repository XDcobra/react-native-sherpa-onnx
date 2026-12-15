/**
 * The keyword spotting init defaults the TS docs state (types.ts) and the docs page
 * (kws-streaming.md) equal the shared C++ defaults (sherpa-onnx-kws-init-defaults.h), which both
 * bridges use. A default changed on one side only fails here instead of drifting again, and no
 * bridge (Kotlin, ObjC++, the TS bridge builder) keeps an init literal, a parser, an instance gate
 * or an instance code of its own.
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

const HEADER = 'android/src/main/cpp/kws/sherpa-onnx-kws-init-defaults.h';
const ROWS = 'android/src/main/cpp/kws/sherpa-onnx-kws-init.h';
const IOS = 'ios/kws/bridge/SherpaOnnx+KeywordSpotting.mm';
const HEADING = '### Init option rules';

describe('kws init defaults: TS docs equal the C++ defaults', () => {
  it('the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/kws/types.ts',
      docSection: { path: 'docs/kws-streaming.md', heading: HEADING },
      keyMap: {
        keywordsScore: 'kKeywordsScore',
        keywordsThreshold: 'kKeywordsThreshold',
        numTrailingBlanks: 'kNumTrailingBlanks',
        maxActivePaths: 'kMaxActivePaths',
        numThreads: 'kNumThreads',
        provider: 'kProvider',
        debug: 'kDebug',
      },
    });
  });

  it('the chunk size doc states the shared default', () => {
    const header = read(HEADER);
    const chunk = header.match(/kKwsChunkSizeDefault\s*=\s*(\d+)/);
    expect(chunk).not.toBeNull();
    expect(read('src/kws/types.ts')).toContain(
      `default is ${(chunk as RegExpMatchArray)[1]}`
    );
  });

  it('the codegen spec, the iOS put-list and the native option keys are one set', () => {
    expectInitBridgeKeysMatch({
      codegenSpec: {
        path: 'src/NativeSherpaOnnx.ts',
        typeName: 'KwsInitBridgeOptions',
      },
      rows: { path: ROWS, tableName: 'kKwsInitRows' },
      ios: { path: IOS, method: 'initializeKws' },
      // The model files are plain option keys named by rows (no envelope).
      envelope: false,
    });
  });

  it('the guards report a drift', () => {
    expect(() =>
      expectInitBridgeKeysMatch({
        codegenSpec: {
          path: 'src/NativeSherpaOnnx.ts',
          typeName: 'StreamingSttInitBridgeOptions',
        },
        rows: { path: ROWS, tableName: 'kKwsInitRows' },
        ios: { path: IOS, method: 'initializeKws' },
        envelope: false,
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/kws/types.ts',
        docSection: { path: 'docs/kws-streaming.md', heading: HEADING },
        keyMap: { numThreads: 'kProvider' },
      })
    ).toThrow(/numThreads/);
  });
});

describe('kws init: the bridges only convert', () => {
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/kws/facade/SherpaOnnxKwsHelper.kt'
  );
  const worker = read(
    'android/src/main/java/com/sherpaonnx/kws/pipeline/KwsStreamingPipelineWorker.kt'
  );
  const jni = read('android/src/main/cpp/jni/kws/sherpa-onnx-kws-jni.cpp');
  const ios = read(IOS);
  const iosWorker = read('ios/kws/pipeline/KwsStreamingPipelineWorker.mm');
  const ts = read('src/kws/kwsNativeBridge.ts');
  const initIos = ios.slice(
    ios.indexOf('- (void)initializeKws:'),
    ios.indexOf('- (void)startKwsPipeline:')
  );

  it('the platform scalar parsers, state maps and the Kotlin instance mirror are gone', () => {
    expect(ios).not.toMatch(
      /g_kws_instances|g_kws_instance_to_pipeline|ReadRequiredPath|GetKwsInstance/
    );
    expect(kotlin).not.toMatch(/nativeHasInstance|KwsInstance\b|instances\./);
    expect(
      existsSync(
        join(ROOT, 'android/src/main/cpp/kws/sherpa-onnx-kws-init.cpp')
      )
    ).toBe(true);
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals =
      /\bnumThreads\b[^\n]*\b1\b|"cpu"|coerceAtLeast|MAX\(1|\b1\.5f?\b|\b0\.25f?\b/;
    expect(
      strip(
        kotlin.slice(
          kotlin.indexOf('fun initializeKws('),
          kotlin.indexOf('fun startKwsPipeline(')
        )
      )
    ).not.toMatch(literals);
    expect(strip(initIos)).not.toMatch(literals);
    expect(strip(ts)).not.toMatch(/numThreads[^\n]*\b1\b|'cpu'/);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call', () => {
    expect(kotlin).toContain('typedOptionMap(options)');
    expect(kotlin).toMatch(
      /private external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*quiesce: Runnable,\s*\)/
    );
  });

  it('iOS and Android resolve through the same C++ entry, before the registry is touched', () => {
    expect(ios).toContain('ResolveKwsInit(');
    expect(jni).toContain('sherpaonnx::ResolveKwsInit');
    expect(
      strip(read('android/src/main/cpp/kws/sherpa-onnx-kws-engine-wrapper.cpp'))
    ).not.toContain('ResolveKwsInit');
  });

  it('every use goes through the native lease registry; no Kotlin gate, no Kotlin instance map', () => {
    expect(ios).toMatch(/SoReinitGuarded\(\s*KwsEngines\(\),/);
    expect(ios).toMatch(/SoRemoveOrReject\([^;]*?\bKwsEngines\(\),/);
    expect(ios).toContain('KwsEngines().acquire(');
    expect(jni).toContain('JniInitializeEngine<');
    expect(jni).toContain('JniUnloadEngine(env, g_kws');
    expect(`${kotlin}\n${worker}`).not.toMatch(
      bannedInstanceState(/ConcurrentHashMap|InstanceSerialRunner/)
    );
  });

  it('a re-init of an existing id is a re-init, not a rejected duplicate', () => {
    expect(`${kotlin}\n${initIos}`).not.toMatch(/already exists/);
  });

  it('a worker ends quietly as stopped when its engine is destroyed or re-initialized', () => {
    expect(worker).toMatch(
      /StreamingPipelineRegistry\.noteStopped\(pipelineId\)/
    );
    expect(iosWorker).toContain('wrapper_.reset()');
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const codes =
      /KWS_(INVALID_ARGUMENT|INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|NOT_INITIALIZED|PIPELINE_INSTANCE_NOT_FOUND)/;
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(initIos)).not.toMatch(codes);
    expect(ios).not.toContain('KWS_PIPELINE_INSTANCE_NOT_FOUND');
    expect(`${kotlin}\n${worker}`).not.toContain(
      'KWS_PIPELINE_INSTANCE_NOT_FOUND'
    );
    expect(read(ROWS)).toMatch(/kKwsCodes\{/);
  });
});
