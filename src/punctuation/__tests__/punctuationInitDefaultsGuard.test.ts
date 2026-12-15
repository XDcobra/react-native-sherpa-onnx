/**
 * The punctuation init defaults the TS docs state (types.ts, streamingTypes.ts) and the docs pages
 * (punctuation-offline.md, punctuation-streaming.md) equal the shared C++ defaults
 * (sherpa-onnx-punctuation-init-defaults.h), which both bridges use. A default changed on one side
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
  'android/src/main/cpp/punctuation/sherpa-onnx-punctuation-init-defaults.h';
const KEY_MAP = {
  numThreads: 'kNumThreads',
  provider: 'kProvider',
  debug: 'kDebug',
};

describe('punctuation init defaults: TS docs equal the C++ defaults', () => {
  it('the offline TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/punctuation/types.ts',
      docSection: {
        path: 'docs/punctuation-offline.md',
        heading: '### `createPunctuation(options)`',
      },
      keyMap: KEY_MAP,
    });
  });

  it('the streaming TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/punctuation/streamingTypes.ts',
      docSection: {
        path: 'docs/punctuation-streaming.md',
        heading: '### `createStreamingPunctuation(options)`',
      },
      keyMap: KEY_MAP,
    });
  });

  it('the codegen spec, the iOS put-list and the native option keys are one set (offline and streaming)', () => {
    expectInitBridgeKeysMatch({
      codegenSpec: {
        path: 'src/NativeSherpaOnnx.ts',
        typeName: 'PunctuationInitBridgeOptions',
      },
      rows: {
        path: 'android/src/main/cpp/punctuation/sherpa-onnx-punctuation-init.h',
        tableName: 'kPunctuationOfflineInitRows',
      },
      ios: {
        path: 'ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm',
        method: 'initializePunctuation',
      },
    });
    expectInitBridgeKeysMatch({
      codegenSpec: {
        path: 'src/NativeSherpaOnnx.ts',
        typeName: 'PunctuationInitBridgeOptions',
      },
      rows: {
        path: 'android/src/main/cpp/punctuation/sherpa-onnx-punctuation-init.h',
        tableName: 'kPunctuationOnlineInitRows',
      },
      ios: {
        path: 'ios/punctuation/bridge/SherpaOnnx+OnlinePunctuation.mm',
        method: 'initializeStreamingPunctuation',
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
          path: 'android/src/main/cpp/punctuation/sherpa-onnx-punctuation-init.h',
          tableName: 'kPunctuationOfflineInitRows',
        },
        ios: {
          path: 'ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm',
          method: 'initializePunctuation',
        },
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/punctuation/types.ts',
        docSection: {
          path: 'docs/punctuation-offline.md',
          heading: '### `createPunctuation(options)`',
        },
        keyMap: { numThreads: 'kProvider' },
      })
    ).toThrow(/numThreads/);
  });
});

describe('punctuation init: the bridges only convert', () => {
  const offlineKt = read(
    'android/src/main/java/com/sherpaonnx/punctuation/facade/SherpaOnnxPunctuationHelper.kt'
  );
  const onlineKt = read(
    'android/src/main/java/com/sherpaonnx/punctuation/facade/SherpaOnnxOnlinePunctuationHelper.kt'
  );
  const offlineWorker = read(
    'android/src/main/java/com/sherpaonnx/punctuation/pipeline/PunctuationOfflineLivePipelineWorker.kt'
  );
  const onlineWorker = read(
    'android/src/main/java/com/sherpaonnx/punctuation/pipeline/PunctuationPipelineWorker.kt'
  );
  const jni = read(
    'android/src/main/cpp/jni/punctuation/sherpa-onnx-punctuation-jni.cpp'
  );
  const iosOffline = read(
    'ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm'
  );
  const iosOnline = read(
    'ios/punctuation/bridge/SherpaOnnx+OnlinePunctuation.mm'
  );

  it('the Kotlin parser, the platform scalar parsers and the detect-then-init are gone', () => {
    expect(
      existsSync(
        join(
          ROOT,
          'android/src/main/java/com/sherpaonnx/punctuation/config/PunctuationInitOptionsParser.kt'
        )
      )
    ).toBe(false);
    expect(
      existsSync(join(ROOT, 'ios/punctuation/core/PunctuationBridgeState.mm'))
    ).toBe(false);
    expect(`${iosOffline}\n${iosOnline}`).not.toMatch(
      /PunctuationInitScalars|ParsePunctuationInitScalars|FillPunctuationModelPathsFromDict|PunctuationBridgeState|OfflinePunctuationInstanceState/
    );
    expect(`${offlineKt}\n${onlineKt}`).not.toMatch(
      /PunctuationInitOptionsParser|ModelPathValidationNative|nativeDetectPunctuationModel\(modelDir, null|isAutoModelType/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals = /\bnumThreads\b[^\n]*\b1\b|"cpu"|coerceAtLeast|MAX\(1/;
    const kotlinInit = (kt: string, from: string, to: string) =>
      kt.slice(kt.indexOf(from), kt.indexOf(to));
    expect(
      strip(
        kotlinInit(
          offlineKt,
          'fun initializePunctuation(',
          'fun punctuateOfflineTextBuffers('
        )
      )
    ).not.toMatch(literals);
    expect(
      strip(
        kotlinInit(
          onlineKt,
          'fun initializeStreamingPunctuation(',
          'fun processStreamingPunctuationChunk('
        )
      )
    ).not.toMatch(literals);
    const iosInit = (ios: string, from: string, to: string) =>
      ios.slice(ios.indexOf(from), ios.indexOf(to));
    expect(
      strip(
        iosInit(
          iosOffline,
          '- (void)initializePunctuation:',
          '- (void)punctuateOfflineTextBuffers:'
        )
      )
    ).not.toMatch(literals);
    expect(
      strip(
        iosInit(
          iosOnline,
          '- (void)initializeStreamingPunctuation:',
          '- (void)processStreamingPunctuationChunk:'
        )
      )
    ).not.toMatch(literals);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call', () => {
    for (const kt of [offlineKt, onlineKt]) {
      expect(kt).toContain('typedOptionMap(options)');
      expect(kt).toMatch(
        /private external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,\s*quiesce: Runnable,\s*\)/
      );
    }
  });

  it('iOS and Android resolve through the same C++ entries', () => {
    expect(iosOffline).toContain('ResolvePunctuationOfflineInit(');
    expect(iosOnline).toContain('ResolvePunctuationOnlineInit(');
    expect(jni).toContain('sherpaonnx::ResolvePunctuationOfflineInit');
    expect(jni).toContain('sherpaonnx::ResolvePunctuationOnlineInit');
  });

  it('the quantization of an auto init reaches the detection (the shared Resolve passes it)', () => {
    const init = read(
      'android/src/main/cpp/punctuation/sherpa-onnx-punctuation-init.cpp'
    );
    expect(init).toMatch(/DetectPunctuationModel\([^;]*envelope\.quantization/);
    expect(`${iosOffline}\n${iosOnline}`).not.toContain(
      'DetectPunctuationModel('
    );
  });

  it('every use goes through the native lease registry; no Kotlin gate, no Kotlin instance map', () => {
    expect(iosOffline).toMatch(/SoReinitGuarded\(\s*g_punct_offline_engines,/);
    expect(iosOffline).toMatch(
      /SoRemoveOrReject\([^;]*?\bg_punct_offline_engines,/
    );
    expect(iosOnline).toMatch(/SoReinitGuarded\(\s*g_punct_online_engines,/);
    expect(iosOnline).toMatch(
      /SoRemoveOrReject\([^;]*?\bg_punct_online_engines,/
    );
    expect(jni).toContain('JniInitializeEngine<');
    expect(jni).toContain('JniUnloadEngine(env, g_punct_offline');
    expect(jni).toContain('JniUnloadEngine(env, g_punct_online');
    expect(`${iosOffline}\n${iosOnline}\n${jni}`).not.toMatch(
      /g_punct_(offline|online)(_engines)?\.get\(/
    );
    expect(
      `${offlineKt}\n${onlineKt}\n${offlineWorker}\n${onlineWorker}`
    ).not.toMatch(bannedInstanceState(/InstanceIds/));
  });

  it('a worker ends quietly as stopped when its engine is destroyed or re-initialized', () => {
    expect(offlineWorker).toMatch(/override fun isEngineGone/);
    expect(onlineWorker).toContain('noteStopped(pipelineId)');
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const codes =
      /PUNCTUATION_(INVALID_ARGUMENT|INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|INSTANCE_NOT_FOUND)/;
    const objc =
      /@"PUNCTUATION_(INVALID_ARGUMENT|INIT_FAILED|INSTANCE_NOT_FOUND)"/;
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(iosOffline)).not.toMatch(objc);
    expect(strip(iosOnline)).not.toMatch(objc);
    expect(strip(offlineKt)).not.toMatch(/"PUNCTUATION_INSTANCE_/);
    expect(strip(onlineKt)).not.toMatch(/"PUNCTUATION_INSTANCE_/);
    expect(
      read('android/src/main/cpp/punctuation/sherpa-onnx-punctuation-init.h')
    ).toMatch(/kPunctuationCodes\{/);
  });
});
