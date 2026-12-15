/**
 * The audio tagging init defaults the TS docs state (types.ts) and the docs page
 * (language-identification-offline.md) equal the shared C++ defaults
 * (sherpa-onnx-audio-tagging-init-defaults.h), which both bridges use. A default changed on one side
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
  'android/src/main/cpp/audio_tagging/sherpa-onnx-audio-tagging-init-defaults.h';
const ROWS =
  'android/src/main/cpp/audio_tagging/sherpa-onnx-audio-tagging-init.h';
const IOS = 'ios/audio-tagging/bridge/SherpaOnnx+AudioTagging.mm';
const HEADING = '### `createAudioTagging(options)`';

describe('audio tagging init defaults: TS docs equal the C++ defaults', () => {
  it('the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/audio-tagging/types.ts',
      docSection: {
        path: 'docs/audio-tagging-offline.md',
        heading: HEADING,
      },
      keyMap: {
        topK: 'kTopK',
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
        typeName: 'AudioTaggingInitBridgeOptions',
      },
      rows: { path: ROWS, tableName: 'kAudioTaggingInitRows' },
      ios: { path: IOS, method: 'initializeAudioTagging' },
    });
  });

  it('the guards report a drift', () => {
    expect(() =>
      expectInitBridgeKeysMatch({
        codegenSpec: {
          path: 'src/NativeSherpaOnnx.ts',
          typeName: 'StreamingSttInitBridgeOptions',
        },
        rows: { path: ROWS, tableName: 'kAudioTaggingInitRows' },
        ios: { path: IOS, method: 'initializeAudioTagging' },
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/audio-tagging/types.ts',
        docSection: {
          path: 'docs/audio-tagging-offline.md',
          heading: HEADING,
        },
        keyMap: { numThreads: 'kProvider' },
      })
    ).toThrow(/numThreads/);
  });
});

describe('audio tagging init: the bridges only convert', () => {
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/audiotagging/facade/SherpaOnnxAudioTaggingHelper.kt'
  );
  const liveKotlin = read(
    'android/src/main/java/com/sherpaonnx/audiotagging/facade/SherpaOnnxAudioTaggingLivePipelineHelper.kt'
  );
  const worker = read(
    'android/src/main/java/com/sherpaonnx/audiotagging/pipeline/AudioTaggingOfflineLivePipelineWorker.kt'
  );
  const jni = read(
    'android/src/main/cpp/jni/audio_tagging/sherpa-onnx-audio-tagging-jni.cpp'
  );
  const ios = read(IOS);
  const iosLive = read(
    'ios/audio-tagging/bridge/SherpaOnnx+AudioTaggingLive.mm'
  );
  const iosWorker = read(
    'ios/audio-tagging/pipeline/AudioTaggingOfflineLivePipelineWorker.mm'
  );
  const ts = read('src/audio-tagging/audioTaggingNativeBridge.ts');

  it('the platform scalar parsers, state maps and the Kotlin instance mirror are gone', () => {
    expect(
      existsSync(
        join(
          ROOT,
          'android/src/main/java/com/sherpaonnx/audiotagging/core/AudioTaggingInstances.kt'
        )
      )
    ).toBe(false);
    expect(
      existsSync(
        join(ROOT, 'ios/audio-tagging/core/AudioTaggingBridgeState.mm')
      )
    ).toBe(false);
    expect(`${ios}\n${iosLive}\n${iosWorker}`).not.toMatch(
      /AudioTaggingInstanceState|LookupAudioTagging|RemoveAudioTagging|g_audio_tagging_instances/
    );
    expect(kotlin).not.toMatch(
      /nativeHasInstance|AudioTaggingInstance\b|getInstance\(/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals = /\bnumThreads\b[^\n]*\b1\b|"cpu"|coerceAtLeast|MAX\(1/;
    expect(
      strip(
        kotlin.slice(
          kotlin.indexOf('fun initializeAudioTagging('),
          kotlin.indexOf('fun tagAudioOffline(')
        )
      )
    ).not.toMatch(literals);
    expect(
      strip(
        ios.slice(
          ios.indexOf('- (void)initializeAudioTagging:'),
          ios.indexOf('- (void)tagAudioOffline:')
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
    expect(ios).toContain('ResolveAudioTaggingInit(');
    expect(jni).toContain('sherpaonnx::ResolveAudioTaggingInit');
  });

  it('the quantization of an auto init reaches the detection (the shared Resolve passes it)', () => {
    const init = read(
      'android/src/main/cpp/audio_tagging/sherpa-onnx-audio-tagging-init.cpp'
    );
    expect(init).toMatch(
      /DetectAudioTaggingModel\([^;]*envelope\.quantization/
    );
    expect(`${ios}\n${jni}`).not.toContain('DetectAudioTaggingModel(');
    expect(read('src/nativeBridge/initBridge.ts')).toContain('quantization');
  });

  it('every use goes through the native lease registry; no Kotlin gate, no Kotlin instance map', () => {
    expect(ios).toMatch(/SoReinitGuarded\(\s*AudioTaggingEngines\(\),/);
    expect(ios).toMatch(/SoRemoveOrReject\([^;]*?\bAudioTaggingEngines\(\),/);
    expect(iosLive).toContain('AudioTaggingEngines().acquire(');
    expect(jni).toContain('JniInitializeEngine<');
    expect(jni).toContain('JniUnloadEngine(env, g_audio_tagging');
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
      /AUDIO_TAGGING_(INVALID_ARGUMENT|INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|INSTANCE_NOT_FOUND|NOT_INITIALIZED)/;
    const initIos = ios.slice(
      ios.indexOf('- (void)initializeAudioTagging:'),
      ios.indexOf('- (void)tagAudioOffline:')
    );
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(initIos)).not.toMatch(codes);
    expect(strip(iosLive)).not.toMatch(
      /AUDIO_TAGGING_(NOT_INITIALIZED|INSTANCE_NOT_FOUND)/
    );
    expect(read(ROWS)).toMatch(/kAudioTaggingCodes\{/);
  });
});
