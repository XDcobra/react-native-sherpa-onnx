/**
 * The speaker embedding init defaults the TS docs state (types.ts) and the docs page
 * (speaker-identification-offline.md) equal the shared C++ defaults
 * (sherpa-onnx-speaker-embedding-init-defaults.h), which both bridges use. A default changed on
 * one side only fails here instead of drifting again, and no bridge (Kotlin, ObjC++, the TS bridge
 * builder, the speaker identification live start) keeps an init literal, a parser, an instance
 * gate, an instance map or an instance code of its own: both platforms use the one shared
 * extractor and manager registry (speaker-embedding-registry.h).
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
  'android/src/main/cpp/speaker-embedding/sherpa-onnx-speaker-embedding-init-defaults.h';
const ROWS =
  'android/src/main/cpp/speaker-embedding/sherpa-onnx-speaker-embedding-init.h';
const IOS =
  'ios/speaker-embedding/bridge/SherpaOnnx+SpeakerEmbeddingInference.mm';
const HEADING = '### `createSpeakerIdentification(options)`';

describe('speaker embedding init defaults: TS docs equal the C++ defaults', () => {
  it('the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/speaker-embedding/types.ts',
      docSection: {
        path: 'docs/speaker-identification-offline.md',
        heading: HEADING,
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
        typeName: 'SpeakerEmbeddingInitBridgeOptions',
      },
      rows: { path: ROWS, tableName: 'kSpeakerEmbeddingInitRows' },
      ios: { path: IOS, method: 'initializeSpeakerEmbeddingExtractor' },
    });
  });

  it('the guards report a drift', () => {
    expect(() =>
      expectInitBridgeKeysMatch({
        codegenSpec: {
          path: 'src/NativeSherpaOnnx.ts',
          typeName: 'StreamingSttInitBridgeOptions',
        },
        rows: { path: ROWS, tableName: 'kSpeakerEmbeddingInitRows' },
        ios: { path: IOS, method: 'initializeSpeakerEmbeddingExtractor' },
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/speaker-embedding/types.ts',
        docSection: {
          path: 'docs/speaker-identification-offline.md',
          heading: HEADING,
        },
        keyMap: { numThreads: 'kProvider' },
      })
    ).toThrow(/numThreads/);
  });
});

describe('speaker embedding init: the bridges only convert', () => {
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/speakerembedding/facade/SherpaOnnxSpeakerEmbeddingHelper.kt'
  );
  const sidHelper = read(
    'android/src/main/java/com/sherpaonnx/speakeridentification/facade/SherpaOnnxSpeakerIdentificationLivePipelineHelper.kt'
  );
  const worker = read(
    'android/src/main/java/com/sherpaonnx/speakeridentification/pipeline/SpeakerIdentificationOfflineLivePipelineWorker.kt'
  );
  const jni = read(
    'android/src/main/cpp/jni/speaker-embedding/sherpa-onnx-speaker-embedding-jni.cpp'
  );
  const ios = read(IOS);
  const sidIos = read(
    'ios/speaker-identification/bridge/SherpaOnnx+SpeakerIdentificationLive.mm'
  );
  const registry = read(
    'android/src/main/cpp/speaker-embedding/speaker-embedding-registry.h'
  );

  it('the Kotlin parser, the iOS bridge state maps and the platform path fillers are gone', () => {
    expect(
      existsSync(
        join(
          ROOT,
          'android/src/main/java/com/sherpaonnx/speakerembedding/config/SpeakerEmbeddingInitOptionsParser.kt'
        )
      )
    ).toBe(false);
    expect(ios).not.toMatch(
      /FillSpeakerEmbeddingModelPathsFromDict|g_speaker_embedding_(mutex|extractors|managers)|LookupExtractor|LookupManager|ModelTypeOrAuto/
    );
    expect(kotlin).not.toMatch(
      /SpeakerEmbeddingInitOptionsParser|isAutoModelType|nativeInitializeExtractorAuto|nativeInitializeExtractorCustom|pathsToHashMap/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals = /\bnumThreads\b[^\n]*\b1\b|"cpu"|coerceAtLeast|MAX\(1/;
    expect(
      strip(
        kotlin.slice(
          kotlin.indexOf('fun initializeSpeakerEmbeddingExtractor('),
          kotlin.indexOf('fun computeSpeakerEmbeddingOffline(')
        )
      )
    ).not.toMatch(literals);
    expect(
      strip(
        ios.slice(
          ios.indexOf('- (void)initializeSpeakerEmbeddingExtractor:'),
          ios.indexOf('- (void)computeSpeakerEmbeddingOffline:')
        )
      )
    ).not.toMatch(literals);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call', () => {
    expect(kotlin).toContain('typedOptionMap(options)');
    expect(kotlin).toMatch(
      /private external fun nativeInitializeExtractor\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,\s*quiesce: Runnable,\s*\)/
    );
  });

  it('iOS and Android resolve through the same C++ entries', () => {
    expect(ios).toContain('ResolveSpeakerEmbeddingInit(');
    expect(ios).toContain('ResolveSpeakerEmbeddingManagerInit(');
    expect(jni).toContain('sherpaonnx::ResolveSpeakerEmbeddingInit');
    expect(jni).toContain('sherpaonnx::ResolveSpeakerEmbeddingManagerInit');
  });

  it('the quantization of an auto init reaches the detection (the shared Resolve passes it)', () => {
    const init = read(
      'android/src/main/cpp/speaker-embedding/sherpa-onnx-speaker-embedding-init.cpp'
    );
    expect(init).toMatch(/DetectSpeakerEmbeddingModel\([^;]*quantization/);
    expect(`${ios}\n${jni}`).not.toContain('DetectSpeakerEmbeddingModel(');
  });

  it('both platforms and the speaker identification live start use the one shared registry', () => {
    expect(registry).toContain('SpeakerEmbeddingExtractors()');
    expect(registry).toContain('SpeakerEmbeddingManagers()');
    expect(ios).toMatch(
      /SoReinitGuarded\(\s*sherpaonnx::SpeakerEmbeddingExtractors\(\),/
    );
    expect(ios).toMatch(
      /SoReinitGuarded\(\s*sherpaonnx::SpeakerEmbeddingManagers\(\),/
    );
    expect(ios).toMatch(
      /SoRemoveOrReject\([^;]*?\bsherpaonnx::SpeakerEmbeddingExtractors\(\),/
    );
    expect(ios).toMatch(
      /SoRemoveOrReject\([^;]*?\bsherpaonnx::SpeakerEmbeddingManagers\(\),/
    );
    expect(jni).toContain('JniInitializeEngine<');
    expect(jni).toContain('JniUnloadEngine(env, SpeakerEmbeddingExtractors()');
    expect(jni).toContain('JniUnloadEngine(env, SpeakerEmbeddingManagers()');
    expect(sidIos).toContain('SpeakerEmbeddingExtractors().acquire(');
    expect(sidIos).toContain('SpeakerEmbeddingManagers().acquire(');
    expect(`${sidHelper}\n${kotlin}`).toContain('nativeHasExtractor');
    expect(`${ios}\n${sidIos}\n${jni}`).not.toMatch(
      /g_speaker_embedding|g_sid_/
    );
    expect(`${kotlin}\n${sidHelper}\n${worker}`).not.toMatch(
      bannedInstanceState(/activeInstanceIds/)
    );
  });

  it('a live worker ends quietly as stopped when its engine is destroyed or re-initialized', () => {
    expect(worker).toMatch(/override fun isEngineGone/);
    expect(kotlin).toContain('livePipelines.stopActive(instanceId)');
  });

  it('the bridges write no init or instance code of their own (the C++ code rows do)', () => {
    const codes =
      /SPEAKER_EMBEDDING_(INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|INSTANCE_NOT_FOUND|OUT_OF_MEMORY)/;
    const initIos = ios.slice(
      ios.indexOf('- (void)initializeSpeakerEmbeddingExtractor:'),
      ios.indexOf('- (void)computeSpeakerEmbeddingOffline:')
    );
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(initIos)).not.toMatch(codes);
    const rows = read(ROWS);
    expect(rows).toMatch(/kSpeakerEmbeddingCodes\{/);
    expect(rows).toMatch(/kSpeakerEmbeddingManagerCodes\{/);
  });
});
