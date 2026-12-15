/**
 * The VAD init defaults the TS docs state (types.ts) and the docs page (vad-streaming.md) equal
 * the shared C++ defaults (sherpa-onnx-vad-init-defaults.h), which both bridges use. A default
 * changed on one side only fails here instead of drifting again, and no bridge (Kotlin, ObjC++,
 * the TS bridge builder) keeps an init literal or a parser of its own.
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

describe('VAD init defaults: TS docs equal the C++ defaults', () => {
  it('the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: 'android/src/main/cpp/vad/sherpa-onnx-vad-init-defaults.h',
      types: 'src/vad/types.ts',
      docSection: {
        path: 'docs/vad-streaming.md',
        heading: '### `createStreamingVad(options)`',
      },
      keyMap: {
        sampleRate: 'kSampleRate',
        numThreads: 'kNumThreads',
        provider: 'kProvider',
        debug: 'kDebug',
        scoreThreshold: 'kScoreThreshold',
        minSpeechDurationMs: 'kMinSpeechDurationMs',
        minSilenceDurationMs: 'kMinSilenceDurationMs',
        maxSpeechDurationMs: 'kMaxSpeechDurationMs',
        windowSize: [
          { constant: 'kWindowSizeSilero', kind: 'silero_vad' },
          { constant: 'kWindowSizeTen', kind: 'ten_vad' },
        ],
      },
    });
  });

  it('the codegen spec, the iOS put-list and the native option keys are one set', () => {
    expectInitBridgeKeysMatch({
      codegenSpec: {
        path: 'src/NativeSherpaOnnx.ts',
        typeName: 'VadInitBridgeOptions',
      },
      rows: {
        path: 'android/src/main/cpp/vad/sherpa-onnx-vad-init.h',
        tableName: 'kVadInitRows',
      },
      ios: {
        path: 'ios/vad/bridge/SherpaOnnx+VAD.mm',
        method: 'initializeVad',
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
          path: 'android/src/main/cpp/vad/sherpa-onnx-vad-init.h',
          tableName: 'kVadInitRows',
        },
        ios: {
          path: 'ios/vad/bridge/SherpaOnnx+VAD.mm',
          method: 'initializeVad',
        },
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: 'android/src/main/cpp/vad/sherpa-onnx-vad-init-defaults.h',
        types: 'src/vad/types.ts',
        docSection: {
          path: 'docs/vad-streaming.md',
          heading: '### `createStreamingVad(options)`',
        },
        keyMap: { sampleRate: 'kMaxSpeechDurationMs' },
      })
    ).toThrow(/sampleRate: Default 16000 != 5000/);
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
      /private external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,\s*quiesce: Runnable,\s*\)/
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

  it('every use goes through the native lease registry; no Kotlin gate, no Kotlin instance map', () => {
    const jni = read('android/src/main/cpp/jni/vad/sherpa-onnx-vad-jni.cpp');
    expect(ios).toMatch(/SoReinitGuarded\(\s*g_vad_engines,/);
    expect(ios).toMatch(/SoRemoveOrReject\([^;]*?\bg_vad_engines,/);
    expect(jni).toMatch(/SoReinitGuarded\(\s*g_vad,/);
    expect(jni).toContain('JniUnloadEngine(env, g_vad,');
    // No engine pointer is handed out without a lease.
    expect(`${ios}\n${jni}`).not.toMatch(/g_vad(_engines)?\.get\(/);
    const worker = read(
      'android/src/main/java/com/sherpaonnx/vad/pipeline/VadPipelineWorker.kt'
    );
    expect(`${kotlin}\n${worker}\n${models}`).not.toMatch(
      bannedInstanceState()
    );
    expect(kotlin).not.toMatch(
      /instances\[|ConcurrentHashMap<String, VadInstanceConfig>/
    );
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const jni = read('android/src/main/cpp/jni/vad/sherpa-onnx-vad-jni.cpp');
    const codes =
      /VAD_(INVALID_ARGUMENT|INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|INSTANCE_NOT_FOUND)/;
    const strip = (src: string) =>
      src.replace(/\/\/[^\n]*|\/\*[\s\S]*?\*\//g, '');
    expect(strip(kotlin)).not.toMatch(codes);
    expect(strip(jni)).not.toMatch(codes);
    const iosInit = ios.slice(
      ios.indexOf('- (void)initializeVad:'),
      ios.indexOf('- (void)startVadPipeline:')
    );
    expect(strip(iosInit)).not.toMatch(codes);
    expect(read('android/src/main/cpp/vad/sherpa-onnx-vad-init.h')).toMatch(
      /kVadCodes\{/
    );
  });
});
