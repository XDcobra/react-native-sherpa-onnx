/**
 * The enhancement init defaults the TS docs state (types.ts) and the docs pages
 * (enhancement-offline.md, enhancement-streaming.md) equal the shared C++ defaults
 * (sherpa-onnx-enhancement-init-defaults.h), which both bridges use. A default changed on one side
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
  'android/src/main/cpp/enhancement/sherpa-onnx-enhancement-init-defaults.h';
const KEY_MAP = {
  numThreads: 'kNumThreads',
  provider: 'kProvider',
  debug: 'kDebug',
};

describe('enhancement init defaults: TS docs equal the C++ defaults', () => {
  it('the TS option docs and both docs pages state the native defaults', () => {
    for (const docSection of [
      {
        path: 'docs/enhancement-offline.md',
        heading: '### `createEnhancement(options)`',
      },
      {
        path: 'docs/enhancement-streaming.md',
        heading: '### `createStreamingEnhancement(options)`',
      },
    ]) {
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/enhancement/types.ts',
        docSection,
        keyMap: KEY_MAP,
      });
    }
  });

  it('the codegen spec, the iOS put-list and the native option keys are one set (offline and streaming)', () => {
    for (const method of [
      'initializeEnhancement',
      'initializeStreamingEnhancement',
    ]) {
      expectInitBridgeKeysMatch({
        codegenSpec: {
          path: 'src/NativeSherpaOnnx.ts',
          typeName: 'EnhancementInitBridgeOptions',
        },
        rows: {
          path: 'android/src/main/cpp/enhancement/sherpa-onnx-enhancement-init.h',
          tableName: 'kEnhancementInitRows',
        },
        ios: {
          path: 'ios/enhancement/bridge/SherpaOnnx+EnhancementDetect.mm',
          method,
          helper: 'bool EnhancementOptionMaps(',
        },
      });
    }
  });

  it('the guards report a drift', () => {
    expect(() =>
      expectInitBridgeKeysMatch({
        codegenSpec: {
          path: 'src/NativeSherpaOnnx.ts',
          typeName: 'StreamingSttInitBridgeOptions',
        },
        rows: {
          path: 'android/src/main/cpp/enhancement/sherpa-onnx-enhancement-init.h',
          tableName: 'kEnhancementInitRows',
        },
        ios: {
          path: 'ios/enhancement/bridge/SherpaOnnx+EnhancementDetect.mm',
          method: 'initializeEnhancement',
          helper: 'bool EnhancementOptionMaps(',
        },
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/enhancement/types.ts',
        docSection: {
          path: 'docs/enhancement-offline.md',
          heading: '### `createEnhancement(options)`',
        },
        keyMap: { numThreads: 'kProvider' },
      })
    ).toThrow(/numThreads/);
  });
});

describe('enhancement init: the bridges only convert', () => {
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/enhancement/facade/SherpaOnnxEnhancementHelper.kt'
  );
  const offlineWorker = read(
    'android/src/main/java/com/sherpaonnx/enhancement/pipeline/EnhancementOfflineLivePipelineWorker.kt'
  );
  const onlineWorker = read(
    'android/src/main/java/com/sherpaonnx/enhancement/pipeline/EnhancementPipelineWorker.kt'
  );
  const jni = read(
    'android/src/main/cpp/jni/enhancement/sherpa-onnx-enhancement-jni.cpp'
  );
  const iosInit = read(
    'ios/enhancement/bridge/SherpaOnnx+EnhancementDetect.mm'
  );
  const iosOffline = read(
    'ios/enhancement/bridge/SherpaOnnx+EnhancementOffline.mm'
  );
  const iosOnline = read(
    'ios/enhancement/bridge/SherpaOnnx+EnhancementOnline.mm'
  );

  it('the Kotlin parser, the Kotlin instance mirror and the platform scalar parsers are gone', () => {
    for (const gone of [
      'android/src/main/java/com/sherpaonnx/enhancement/config/EnhancementInitOptionsParser.kt',
      'android/src/main/java/com/sherpaonnx/enhancement/core/EnhancementInstances.kt',
    ]) {
      expect(existsSync(join(ROOT, gone))).toBe(false);
    }
    expect(iosInit).not.toMatch(
      /EnhancementInitScalars|ParseEnhancementInitScalars|FillEnhancementModelPathsFromDict|EnhancementInstanceState|g_enhancement_mutex/
    );
    expect(kotlin).not.toMatch(
      /EnhancementInitOptionsParser|ModelPathValidationNative|isAutoModelType|nativeInitializeOfflineAuto|nativeInitializeOfflineCustom|nativeInitializeOnlineAuto|nativeInitializeOnlineCustom/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals = /\bnumThreads\b[^\n]*\b1\b|"cpu"|coerceAtLeast|MAX\(1/;
    const kotlinInit = kotlin.slice(
      kotlin.indexOf('fun initializeEnhancement('),
      kotlin.indexOf('fun enhanceOfflineAudioBuffers(')
    );
    expect(strip(kotlinInit)).not.toMatch(literals);
    expect(strip(iosInit)).not.toMatch(literals);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call per engine', () => {
    expect(kotlin).toContain('typedOptionMap(options)');
    for (const name of ['nativeInitializeOffline', 'nativeInitializeOnline']) {
      expect(kotlin).toMatch(
        new RegExp(
          `private external fun ${name}\\(\\s*instanceId: String,\\s*options: HashMap<String, Any>,\\s*modelPaths: HashMap<String, Any>\\?,\\s*quiesce: Runnable,\\s*\\)`
        )
      );
    }
  });

  it('iOS and Android resolve through the same C++ entry', () => {
    expect(iosInit).toContain('ResolveEnhancementInit(');
    expect(jni).toContain('sherpaonnx::ResolveEnhancementInit');
  });

  it('the quantization of an auto init reaches the detection (the shared Resolve passes it)', () => {
    const init = read(
      'android/src/main/cpp/enhancement/sherpa-onnx-enhancement-init.cpp'
    );
    expect(init).toMatch(/DetectEnhancementModel\([^;]*envelope\.quantization/);
    // The public detect call stays in its own bridge method; the init paths never detect.
    const afterDetect = iosInit.slice(
      iosInit.indexOf('- (void)initializeEnhancement:')
    );
    expect(`${afterDetect}\n${iosOffline}\n${iosOnline}\n${jni}`).not.toContain(
      'DetectEnhancementModel('
    );
  });

  it('every use goes through the native lease registry; no Kotlin gate, no Kotlin instance map', () => {
    expect(iosInit).toMatch(/SoReinitGuarded\(\s*registry,/);
    expect(iosOffline).toMatch(
      /SoRemoveOrReject\([^;]*?\bg_enhancement_engines,/
    );
    expect(iosOnline).toMatch(
      /SoRemoveOrReject\([^;]*?\bg_online_enhancement_engines,/
    );
    expect(jni).toContain('g_offline');
    expect(jni).toContain('JniUnloadEngine(env, g_offline');
    expect(jni).toContain('JniUnloadEngine(env, g_online');
    expect(`${iosInit}\n${iosOffline}\n${iosOnline}\n${jni}`).not.toMatch(
      /g_(online_)?enhancement_engines\.get\(|g_(offline|online)\.get\(/
    );
    expect(`${kotlin}\n${offlineWorker}\n${onlineWorker}`).not.toMatch(
      bannedInstanceState(/instances\[|onlineInstances|ConcurrentHashMap/)
    );
  });

  it('a worker ends quietly as stopped when its engine is destroyed or re-initialized', () => {
    expect(offlineWorker).toMatch(/override fun isEngineGone/);
    expect(onlineWorker).toContain('noteStopped(pipelineId)');
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const codes =
      /ENHANCEMENT_(INVALID_ARGUMENT|INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|INSTANCE_NOT_FOUND)/;
    const objc =
      /@"ENHANCEMENT_(INVALID_ARGUMENT|INIT_FAILED|INSTANCE_NOT_FOUND)"/;
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(iosInit)).not.toMatch(objc);
    expect(strip(iosOnline)).not.toMatch(objc);
    // The offline bridge keeps the voice sample rejection (a rejected sample, not an instance).
    expect(
      strip(iosOffline).replace(/@"ENHANCEMENT_INVALID_ARGUMENT" : /, '')
    ).not.toMatch(/@"ENHANCEMENT_(INIT_FAILED|INSTANCE_NOT_FOUND)"/);
    expect(
      read('android/src/main/cpp/enhancement/sherpa-onnx-enhancement-init.h')
    ).toMatch(/kEnhancementCodes\{/);
  });
});
