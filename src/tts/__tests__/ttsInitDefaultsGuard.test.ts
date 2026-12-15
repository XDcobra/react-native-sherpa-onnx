/**
 * The TTS init defaults the TS docs state (types.ts) and the docs page (tts-offline.md) equal the
 * shared C++ defaults (sherpa-onnx-tts-init-defaults.h), which both bridges use. A default
 * changed on one side only fails here instead of drifting again, and no bridge (Kotlin, ObjC++,
 * JNI, the TS bridge builder) keeps an init literal, a parser (init or generation options), a
 * lexicon resolve, an instance map or a code of its own.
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

const KOTLIN_DIR = 'android/src/main/java/com/sherpaonnx/tts';
const JNI = 'android/src/main/cpp/jni/tts/sherpa-onnx-tts-jni.cpp';
const IOS_DIR = 'ios/tts';
const IOS_INIT = `${IOS_DIR}/bridge/SherpaOnnx+TTSInit.mm`;

describe('TTS init defaults: TS docs equal the C++ defaults', () => {
  it('the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: 'android/src/main/cpp/tts/sherpa-onnx-tts-init-defaults.h',
      types: 'src/tts/types.ts',
      docSection: {
        path: 'docs/tts-offline.md',
        heading: '### `createTts(options)`',
      },
      keyMap: {
        numThreads: 'kNumThreads',
        provider: 'kProvider',
        debug: 'kDebug',
        maxNumSentences: 'kMaxNumSentences',
        silenceScale: 'kSilenceScale',
        noiseScale: 'kNoiseScale',
        noiseScaleW: 'kNoiseScaleW',
        lengthScale: 'kLengthScale',
      },
    });
  });

  it('the codegen spec, the iOS put-list and the native option keys are one set', () => {
    expectInitBridgeKeysMatch({
      codegenSpec: {
        path: 'src/NativeSherpaOnnx.ts',
        typeName: 'TtsInitBridgeOptions',
      },
      rows: {
        path: 'android/src/main/cpp/tts/sherpa-onnx-tts-init.h',
        tableName: 'kTtsInitRows',
      },
      ios: { path: IOS_INIT, method: 'so_initializeTts' },
    });
  });

  it('the guards report a drift', () => {
    expect(() =>
      expectInitBridgeKeysMatch({
        codegenSpec: {
          path: 'src/NativeSherpaOnnx.ts',
          typeName: 'VadInitBridgeOptions',
        },
        rows: {
          path: 'android/src/main/cpp/tts/sherpa-onnx-tts-init.h',
          tableName: 'kTtsInitRows',
        },
        ios: { path: IOS_INIT, method: 'so_initializeTts' },
      })
    ).toThrow(/codegen VadInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: 'android/src/main/cpp/tts/sherpa-onnx-tts-init-defaults.h',
        types: 'src/tts/types.ts',
        docSection: {
          path: 'docs/tts-offline.md',
          heading: '### `createTts(options)`',
        },
        keyMap: { numThreads: 'kSilenceScale' },
      })
    ).toThrow(/numThreads: Default 2 != 0.2/);
  });
});

describe('TTS init and generation: the bridges only convert', () => {
  const kotlinFiles = [
    'service/TtsInitializationService.kt',
    'service/TtsLifecycleService.kt',
    'service/TtsBatchGenerationService.kt',
    'core/SherpaOnnxTtsCoordinator.kt',
    'pipeline/TtsOfflineLivePipelineWorker.kt',
    'nativeapi/TtsNative.kt',
    'config/TtsGenerationOptionsBridge.kt',
  ];
  const kotlin = kotlinFiles.map((f) => read(`${KOTLIN_DIR}/${f}`)).join('\n');
  const jni = read(JNI);
  const iosFiles = [
    'bridge/SherpaOnnx+TTSInit.mm',
    'bridge/SherpaOnnx+TTSBatch.mm',
    'bridge/SherpaOnnx+TTSLifecycle.mm',
    'bridge/SherpaOnnx+TTSOnline.mm',
    'engine/TtsEngineStore.mm',
    'options/TtsGenerationOptionsHelpers.mm',
    'pipeline/TtsOfflineLivePipelineWorker.mm',
  ];
  const ios = iosFiles.map((f) => read(`${IOS_DIR}/${f}`)).join('\n');
  const bridgeTs = read('src/tts/ttsNativeBridge.ts');

  it('the Kotlin parsers, the instance mirror and the detect-then-custom init are gone', () => {
    for (const gone of [
      'config/TtsInitOptionsParser.kt',
      'config/TtsGenerationOptionsParser.kt',
      'core/TtsEngineRepository.kt',
      'core/TtsEngineModels.kt',
      'pipeline/TtsVoiceCloneConfig.kt',
    ]) {
      expect(existsSync(join(ROOT, KOTLIN_DIR, gone))).toBe(false);
    }
    expect(kotlin).not.toMatch(
      /TtsInitOptionsParser|TtsGenerationOptionsParser|nativeInitializeCustom|nativeGenerateWith|nativeHasInstance|ModelPathValidationNative|isAutoModelType|joinAllLexiconPaths|resolveLexiconPath/
    );
    expect(jni).not.toMatch(/nativeInitializeCustom|OptionalJStringToUtf8/);
    expect(ios).not.toMatch(
      /initializeCustom|wrapper->initialize|GenerationExtraFromOptions|VoiceCloneOptionsFromBuffer|noiseScaleOpt|lexiconLanguageIdOpt/
    );
  });

  it('no init default, clamp or scalar parser literal lives in a bridge', () => {
    const literals =
      /\b(0\.667f?|0\.8f?|MAX\(1|llround)\b|silenceScale\s*=\s*0\.2|numSteps\s*=\s*5\b/;
    expect(strip(kotlin)).not.toMatch(literals);
    expect(strip(ios)).not.toMatch(literals);
    expect(strip(jni)).not.toMatch(literals);
    expect(bridgeTs).not.toMatch(/\b0\.667\b|\b0\.8\b/);
  });

  it('Kotlin forwards the options through typedOptionMap in one native call', () => {
    expect(kotlin).toContain('typedOptionMap(options, setOf("modelPaths"))');
    expect(kotlin).toMatch(
      /external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,/
    );
    expect(kotlin).not.toMatch(/initializeTtsAuto|initializeTtsCustom/);
  });

  it('iOS and Android resolve through the same C++ entries', () => {
    for (const entry of [
      'ResolveTtsInit(',
      'ResolveTtsParamsUpdate(',
      'ResolveTtsGenerationOptions(',
      'MakeTtsVoiceCloneOptions(',
    ]) {
      expect(ios).toContain(entry);
      expect(jni).toContain(entry);
    }
    // The lexicon is resolved only in C++.
    expect(`${kotlin}\n${ios}\n${jni}`).not.toMatch(
      /ResolveTtsLexiconPaths|ValidateExplicitTtsLexicon|resolveLexiconPathFromDetect/
    );
  });

  it('every use goes through the native lease registry; no Kotlin gate, no instance map, no ready flag', () => {
    expect(ios).toMatch(/SoReinitGuarded\(\s*g_tts_engines,/);
    expect(ios).toMatch(/SoRemoveOrReject\([^;]*?\bg_tts_engines,/);
    expect(jni).toMatch(/SoReinitGuarded\(\s*g_tts,/);
    expect(jni).toContain('JniUnloadEngine(env, g_tts,');
    expect(`${ios}\n${jni}`).not.toMatch(/g_tts(_engines)?\.get\(/);
    expect(kotlin).not.toMatch(
      bannedInstanceState(
        /ConcurrentHashMap<String, TtsEngineInstance>|\bready\b/
      )
    );
    expect(`${ios}\n${jni}`).not.toMatch(
      /g_tts_instances|g_tts_mutex|TtsInstanceState|engineMutex/
    );
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const codes =
      /TTS_(INVALID_ARGUMENT|INSTANCE_BUSY|INSTANCE_NOT_FOUND|NOT_INITIALIZED|PIPELINE_INSTANCE_NOT_FOUND|UPDATE_FAILED)/;
    expect(strip(kotlin)).not.toMatch(codes);
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(ios)).not.toMatch(codes);
    expect(read('android/src/main/cpp/tts/sherpa-onnx-tts-codes.h')).toMatch(
      /kTtsCodes\{/
    );
  });

  it('the folded codes are gone from the TS surface, the docs and the example', () => {
    const everything = [
      read('src/tts/customConfig.ts'),
      read('src/tts/types.ts'),
      read('docs/tts-offline.md'),
      read('docs/tts-live.md'),
      read('example/src/releaseChecks.ts'),
    ].join('\n');
    expect(everything).not.toMatch(
      /TTS_NOT_INITIALIZED|TTS_PIPELINE_INSTANCE_NOT_FOUND|TTS_UPDATE_FAILED/
    );
    expect(read('src/tts/customConfig.ts')).toMatch(
      /INSTANCE_NOT_FOUND: 'TTS_INSTANCE_NOT_FOUND'[\s\S]*INSTANCE_BUSY: 'TTS_INSTANCE_BUSY'/
    );
  });
});
