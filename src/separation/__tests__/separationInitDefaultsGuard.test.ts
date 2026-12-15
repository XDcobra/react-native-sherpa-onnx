/**
 * The separation init defaults the TS docs state (types.ts) and the docs page (separation-offline.md)
 * equal the shared C++ defaults (sherpa-onnx-separation-init-defaults.h), which both bridges use. A
 * default changed on one side only fails here instead of drifting again, and no bridge (Kotlin,
 * ObjC++, the TS bridge builder) keeps an init literal, a parser, an instance gate or an instance
 * code of its own.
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
  'android/src/main/cpp/separation/sherpa-onnx-separation-init-defaults.h';

describe('separation init defaults: TS docs equal the C++ defaults', () => {
  it('the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/separation/types.ts',
      docSection: {
        path: 'docs/separation-offline.md',
        heading: '### `createSeparation(options)`',
      },
      keyMap: {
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
        typeName: 'SeparationInitBridgeOptions',
      },
      rows: {
        path: 'android/src/main/cpp/separation/sherpa-onnx-separation-init.h',
        tableName: 'kSeparationInitRows',
      },
      ios: {
        path: 'ios/separation/bridge/SherpaOnnx+SeparationOffline.mm',
        method: 'initializeSeparation',
      },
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
          path: 'android/src/main/cpp/separation/sherpa-onnx-separation-init.h',
          tableName: 'kSeparationInitRows',
        },
        ios: {
          path: 'ios/separation/bridge/SherpaOnnx+SeparationOffline.mm',
          method: 'initializeSeparation',
        },
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/separation/types.ts',
        docSection: {
          path: 'docs/separation-offline.md',
          heading: '### `createSeparation(options)`',
        },
        keyMap: { numThreads: 'kProvider' },
      })
    ).toThrow(/numThreads/);
  });
});

describe('separation init: the bridges only convert', () => {
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/separation/facade/SherpaOnnxSeparationHelper.kt'
  );
  const worker = read(
    'android/src/main/java/com/sherpaonnx/separation/pipeline/SeparationOfflineLivePipelineWorker.kt'
  );
  const jni = read(
    'android/src/main/cpp/jni/separation/sherpa-onnx-separation-jni.cpp'
  );
  const ios = read('ios/separation/bridge/SherpaOnnx+SeparationOffline.mm');

  it('the Kotlin parser and the platform scalar parsers are gone', () => {
    expect(
      existsSync(
        join(
          ROOT,
          'android/src/main/java/com/sherpaonnx/separation/config/SeparationInitOptionsParser.kt'
        )
      )
    ).toBe(false);
    expect(
      existsSync(join(ROOT, 'ios/separation/core/SeparationBridgeState.mm'))
    ).toBe(false);
    expect(ios).not.toMatch(
      /SeparationInitScalars|ParseSeparationInitScalars|FillSeparationModelPathsFromDict|SeparationInstanceState|g_separation_mutex|ModelTypeOrAuto/
    );
    expect(kotlin).not.toMatch(
      /SeparationInitOptionsParser|isAutoModelType|nativeInitializeSeparationAuto|nativeInitializeSeparationCustom|pathsToHashMap/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals = /\bnumThreads\b[^\n]*\b1\b|"cpu"|coerceAtLeast|MAX\(1/;
    expect(
      strip(
        kotlin.slice(
          kotlin.indexOf('fun initializeSeparation('),
          kotlin.indexOf('/** Forwards offline separation progress')
        )
      )
    ).not.toMatch(literals);
    expect(
      strip(
        ios.slice(
          ios.indexOf('- (void)initializeSeparation:'),
          ios.indexOf('- (void)separateOfflineAudioBuffers:')
        )
      )
    ).not.toMatch(literals);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call', () => {
    expect(kotlin).toContain('typedOptionMap(options)');
    expect(kotlin).toMatch(
      /private external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,\s*quiesce: Runnable,\s*\)/
    );
  });

  it('iOS and Android resolve through the same C++ entry', () => {
    expect(ios).toContain('ResolveSeparationInit(');
    expect(jni).toContain('sherpaonnx::ResolveSeparationInit');
  });

  it('the quantization of an auto init reaches the detection (the shared Resolve passes it)', () => {
    const init = read(
      'android/src/main/cpp/separation/sherpa-onnx-separation-init.cpp'
    );
    expect(init).toMatch(/DetectSeparationModel\([^;]*envelope\.quantization/);
    expect(`${ios}\n${jni}`).not.toContain('DetectSeparationModel(');
  });

  it('every use goes through the native lease registry; no Kotlin gate, no Kotlin instance map', () => {
    expect(ios).toMatch(/SoReinitGuarded\(\s*g_separation_engines,/);
    expect(ios).toMatch(/SoRemoveOrReject\([^;]*?\bg_separation_engines,/);
    expect(jni).toContain('JniInitializeEngine<');
    expect(jni).toContain('JniUnloadEngine(env, g_separation');
    expect(`${ios}\n${jni}`).not.toMatch(
      /g_separation(_engines)?\.get\(|g_separation_instances/
    );
    expect(`${kotlin}\n${worker}`).not.toMatch(
      bannedInstanceState(/activeInstanceIds|ConcurrentHashMap/)
    );
  });

  it('a worker ends quietly as stopped when its engine is destroyed or re-initialized', () => {
    expect(worker).toMatch(/override fun isEngineGone/);
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const codes =
      /SEPARATION_(INVALID_ARGUMENT|INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|INSTANCE_NOT_FOUND)/;
    const initIos = ios.slice(
      ios.indexOf('- (void)initializeSeparation:'),
      ios.indexOf('- (void)separateOfflineAudioBuffers:')
    );
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(initIos)).not.toMatch(codes);
    expect(
      read('android/src/main/cpp/separation/sherpa-onnx-separation-init.h')
    ).toMatch(/kSeparationCodes\{/);
  });
});
