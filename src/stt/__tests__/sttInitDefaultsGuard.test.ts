/**
 * The offline STT init defaults the TS docs state (types.ts) and the docs page (stt-offline.md)
 * equal the shared C++ defaults (sherpa-onnx-stt-init-defaults.h), which both bridges use. A
 * default changed on one side only fails here instead of drifting again, and no bridge (Kotlin,
 * ObjC++, JNI, the TS bridge builder) keeps an init literal, a parser, an instance map or a code
 * of its own.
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

const KOTLIN =
  'android/src/main/java/com/sherpaonnx/stt/facade/SherpaOnnxSttHelper.kt';
const JNI = 'android/src/main/cpp/jni/stt/sherpa-onnx-stt-jni.cpp';
const IOS = 'ios/stt/bridge/SherpaOnnx+STT.mm';

describe('offline STT init defaults: TS docs equal the C++ defaults', () => {
  it('the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: 'android/src/main/cpp/stt/sherpa-onnx-stt-init-defaults.h',
      types: 'src/stt/types.ts',
      docSection: {
        path: 'docs/stt-offline.md',
        heading: '### `createStt(options)`',
      },
      keyMap: {
        numThreads: 'kNumThreads',
        provider: 'kProvider',
        debug: 'kDebug',
        hotwordsScore: 'kHotwordsScore',
        dither: 'kDither',
      },
    });
  });

  it('the codegen spec, the iOS put-list and the native option keys are one set', () => {
    expectInitBridgeKeysMatch({
      codegenSpec: {
        path: 'src/NativeSherpaOnnx.ts',
        typeName: 'SttInitBridgeOptions',
      },
      rows: {
        path: 'android/src/main/cpp/stt/sherpa-onnx-stt-init.h',
        tableName: 'kSttInitRows',
      },
      ios: { path: IOS, method: 'initializeStt' },
      extraNativeKeys: ['modelOptions'],
    });
  });

  it('the guards report a drift', () => {
    expect(() =>
      expectInitBridgeKeysMatch({
        codegenSpec: {
          path: 'src/NativeSherpaOnnx.ts',
          typeName: 'StreamingSttInitBridgeOptions',
        },
        rows: {
          path: 'android/src/main/cpp/stt/sherpa-onnx-stt-init.h',
          tableName: 'kSttInitRows',
        },
        ios: { path: IOS, method: 'initializeStt' },
        extraNativeKeys: ['modelOptions'],
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: 'android/src/main/cpp/stt/sherpa-onnx-stt-init-defaults.h',
        types: 'src/stt/types.ts',
        docSection: {
          path: 'docs/stt-offline.md',
          heading: '### `createStt(options)`',
        },
        keyMap: { numThreads: 'kHotwordsScore' },
      })
    ).toThrow(/numThreads: Default 1 != 1.5/);
  });
});

describe('offline STT init: the bridges only convert', () => {
  const kotlin = read(KOTLIN);
  const jni = read(JNI);
  const ios = read(IOS);
  const bridgeTs = read('src/stt/sttNativeBridge.ts');

  it('the Kotlin parser, the Kotlin detect-then-custom and the iOS scalar plumbing are gone', () => {
    expect(
      existsSync(
        join(
          ROOT,
          'android/src/main/java/com/sherpaonnx/stt/config/SttInitOptionsParser.kt'
        )
      )
    ).toBe(false);
    expect(kotlin).not.toMatch(
      /SttInitOptionsParser|nativeInitializeCustom|detectSttModel|ModelPathValidationNative|isAutoModelType/
    );
    expect(jni).not.toMatch(/nativeInitializeCustom|OptionalJStringToUtf8/);
    const iosInit = ios.slice(
      ios.indexOf('- (void)initializeStt:'),
      ios.indexOf('- (void)detectSttModel:')
    );
    expect(iosInit).not.toMatch(
      /hotwordsScoreOpt|numThreadsOpt|providerOpt|ditherOpt|initializeCustom|wrapper->initialize/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals = /\b(1\.5f?|16000)\b|MAX\(1|llround|value_or\(1\)/;
    const kotlinInit = kotlin.slice(
      kotlin.indexOf('fun initializeStt('),
      kotlin.indexOf('fun transcribe(')
    );
    expect(kotlinInit).not.toMatch(literals);
    const iosInit = ios.slice(
      ios.indexOf('- (void)initializeStt:'),
      ios.indexOf('- (void)detectSttModel:')
    );
    expect(iosInit).not.toMatch(literals);
    expect(bridgeTs).not.toMatch(literals);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call', () => {
    expect(kotlin).toContain('typedOptionMap(options, INIT_SKIP_KEYS)');
    expect(kotlin).toMatch(
      /private external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,/
    );
    expect(kotlin).not.toMatch(/initializeSttAuto|initializeSttCustom/);
  });

  it('iOS and Android resolve through the same C++ entries', () => {
    expect(ios).toContain('ResolveSttInit(');
    expect(jni).toContain('ResolveSttInit(');
    expect(ios).toContain('ResolveSttSetConfig(');
    expect(jni).toContain('ResolveSttSetConfig(');
  });

  it('every use goes through the native lease registry; no Kotlin gate, no instance map, no ready flag', () => {
    expect(ios).toMatch(/SoReinitGuarded\(\s*g_stt_engines,/);
    expect(ios).toMatch(/SoRemoveOrReject\([^;]*?\bg_stt_engines,/);
    expect(jni).toMatch(/JniInitializeEngine<Config, Result>\(\s*env, g_stt,/);
    expect(jni).toContain('JniUnloadEngine(env, g_stt,');
    expect(`${ios}\n${jni}`).not.toMatch(/g_stt(_engines)?\.get\(/);
    const worker = read(
      'android/src/main/java/com/sherpaonnx/stt/pipeline/SttOfflineLivePipelineWorker.kt'
    );
    expect(`${kotlin}\n${worker}`).not.toMatch(
      bannedInstanceState(
        /ConcurrentHashMap<String, SttEngineInstance>|\bready\b/
      )
    );
    expect(`${ios}\n${jni}`).not.toMatch(
      /g_stt_instances|g_stt_mutex|SttInstanceState/
    );
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const codes =
      /STT_(INVALID_ARGUMENT|INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|INSTANCE_NOT_FOUND|NOT_INITIALIZED|PIPELINE_INSTANCE_NOT_FOUND)/;
    expect(strip(kotlin)).not.toMatch(codes);
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(ios)).not.toMatch(codes);
    expect(read('android/src/main/cpp/stt/sherpa-onnx-stt-codes.h')).toMatch(
      /kSttCodes\{/
    );
  });
});
