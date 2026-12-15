/**
 * The diarization init defaults the TS docs state (types.ts, streamingTypes.ts) and the docs pages
 * (diarization-offline.md, diarization-streaming.md) equal the shared C++ defaults
 * (sherpa-onnx-diarization-init-defaults.h), which both bridges use. A default changed on one side
 * only fails here instead of drifting again, and no bridge (Kotlin, ObjC++, the TS option builders)
 * keeps an init literal, a parser, an instance gate or an instance code of its own. The offline and
 * the streaming engine are separate init tables and registries.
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

const CPP = 'android/src/main/cpp/diarization';
const HEADER = `${CPP}/sherpa-onnx-diarization-init-defaults.h`;
const OFFLINE_ROWS = `${CPP}/sherpa-onnx-diarization-offline-init.h`;
const STREAMING_ROWS = `${CPP}/sherpa-onnx-diarization-streaming-init.h`;
const IOS_OFFLINE = 'ios/diarization/bridge/SherpaOnnx+DiarizationOffline.mm';
const IOS_STREAMING =
  'ios/diarization/bridge/SherpaOnnx+DiarizationStreaming.mm';

/** The default constants of one defaults struct of the header (`struct <name> { ... };`). */
function structBody(header: string, name: string): string {
  const at = header.indexOf(`struct ${name} {`);
  return header.slice(at, header.indexOf('\n};', at));
}

describe('diarization init defaults: TS docs equal the C++ defaults', () => {
  it('the offline TS option docs and the docs page state the native defaults', () => {
    // The checker reads `kName` constants out of the whole header; the offline and streaming
    // structs share some names (kNumThreads, kProvider, ...), the offline ones win here.
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/diarization/types.ts',
      docSection: {
        path: 'docs/diarization-offline.md',
        heading: '### `createDiarization(options)`',
      },
      keyMap: {
        windowShiftRatio: 'kWindowShiftRatio',
        numClusters: 'kNumClusters',
        threshold: 'kThreshold',
        computeConfidence: 'kComputeConfidence',
        minDurationOnMs: 'kMinDurationOnMs',
        minDurationOffMs: 'kMinDurationOffMs',
        minActiveRatio: 'kMinActiveRatio',
        numThreads: 'kNumThreads',
        provider: 'kProvider',
        debug: 'kDebug',
      },
    });
  });

  it('the streaming TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: HEADER,
      types: 'src/diarization/streamingTypes.ts',
      docSection: {
        path: 'docs/diarization-streaming.md',
        heading: '### `createStreamingDiarization(options)`',
      },
      keyMap: {
        numThreads: 'kNumThreads',
        provider: 'kProvider',
        debug: 'kDebug',
        onset: 'kOnset',
        offset: 'kOffset',
        padOnsetUs: 'kPadOnsetUs',
        padOffsetUs: 'kPadOffsetUs',
        minDurationOffMs: 'kMinDurationOffMs',
        medianWindow: 'kMedianWindow',
        chunkLen: 'kChunkLen',
        rightContext: 'kRightContext',
        fifoLen: 'kFifoLen',
      },
    });
    // The two structs keep their own values where the names meet.
    const header = read(HEADER);
    expect(structBody(header, 'DiarizationInitDefaults')).toMatch(
      /kMinDurationOnMs = 300;/
    );
    expect(structBody(header, 'StreamingDiarizationInitDefaults')).toMatch(
      /kMinDurationOnMs = 0;/
    );
  });

  it('the offline codegen spec, the iOS put-list and the native option keys are one set', () => {
    expectInitBridgeKeysMatch({
      codegenSpec: {
        path: 'src/NativeSherpaOnnx.ts',
        typeName: 'DiarizationInitBridgeOptions',
      },
      rows: { path: OFFLINE_ROWS, tableName: 'kDiarizationInitRows' },
      ios: { path: IOS_OFFLINE, method: 'initializeDiarization' },
      envelope: false,
    });
  });

  it('the streaming TS builder keys are exactly the native streaming option keys', () => {
    const rows = read(STREAMING_ROWS);
    const table = rows.slice(
      rows.indexOf('kStreamingDiarizationInitRows[] = {'),
      rows.indexOf('};', rows.indexOf('kStreamingDiarizationInitRows[] = {'))
    );
    const shared: Record<string, string> = {
      NumThreads: 'numThreads',
      Provider: 'provider',
      Debug: 'debug',
    };
    const nativeKeys: string[] = [];
    for (const m of table.matchAll(/::(\w+)\(\s*(?:"(\w+)")?/g)) {
      const key = shared[m[1]!] ?? m[2];
      if (key) nativeKeys.push(key);
    }
    const ts = read('src/diarization/streaming.ts');
    const call = ts.slice(
      ts.indexOf('SherpaOnnx.initializeStreamingDiarization('),
      ts.indexOf('if (!initResult.success)')
    );
    const tsKeys = [
      ...call.matchAll(
        /\{\s*(\w+):\s*(?:encodeProviderRequest\()?options\.\w+/g
      ),
    ].map((m) => m[1]!);
    tsKeys.push('model');
    // The shared scalars come from the one init-bridge helper.
    if (call.includes('...sharedInitBridgeFields(options)'))
      tsKeys.push('numThreads', 'provider', 'debug');
    if (/\{\s*metadata:\s*metadataPath\s*\}/.test(call))
      tsKeys.push('metadata');
    expect([...new Set(tsKeys)].sort()).toEqual([...nativeKeys].sort());
    // The streaming iOS init converts the dictionary key by key (no put-list to drift).
    expect(read(IOS_STREAMING)).toContain('SoOptionMapFromDictionary(options');
  });

  it('the guards report a drift', () => {
    expect(() =>
      expectInitBridgeKeysMatch({
        codegenSpec: {
          path: 'src/NativeSherpaOnnx.ts',
          typeName: 'StreamingSttInitBridgeOptions',
        },
        rows: { path: OFFLINE_ROWS, tableName: 'kDiarizationInitRows' },
        ios: { path: IOS_OFFLINE, method: 'initializeDiarization' },
        envelope: false,
      })
    ).toThrow(/codegen StreamingSttInitBridgeOptions/);
    expect(() =>
      expectInitDefaultsMatch({
        header: HEADER,
        types: 'src/diarization/types.ts',
        docSection: {
          path: 'docs/diarization-offline.md',
          heading: '### `createDiarization(options)`',
        },
        keyMap: { numThreads: 'kProvider' },
      })
    ).toThrow(/numThreads/);
  });
});

describe('diarization init: the bridges only convert', () => {
  const kotlin = read(
    'android/src/main/java/com/sherpaonnx/diarization/facade/SherpaOnnxDiarizationHelper.kt'
  );
  const worker = read(
    'android/src/main/java/com/sherpaonnx/diarization/pipeline/DiarizationStreamingPipelineWorker.kt'
  );
  const jni = read(
    'android/src/main/cpp/jni/diarization/sherpa-onnx-diarization-jni.cpp'
  );
  const iosOffline = read(IOS_OFFLINE);
  const iosStreaming = read(IOS_STREAMING);
  const iosWorker = read(
    'ios/diarization/pipeline/DiarizationStreamingPipelineWorker.mm'
  );
  const tsOffline = read('src/diarization/diarizationNativeBridge.ts');
  const tsStreaming = read('src/diarization/streaming.ts');

  it('the platform scalar parsers and state maps are gone', () => {
    expect(
      existsSync(join(ROOT, 'ios/diarization/core/DiarizationBridgeState.mm'))
    ).toBe(false);
    expect(`${iosOffline}\n${iosStreaming}\n${iosWorker}`).not.toMatch(
      /LookupDiarization|LookupStreamingDiarization|g_diarization_instances|g_streaming_diarization_instances|g_diarization_mutex/
    );
    expect(`${kotlin}\n${worker}`).not.toMatch(
      bannedInstanceState(
        /ConcurrentHashMap|InstanceSerialRunner|streamingSampleRates|optDouble|nativeHasStreamingDiarization/
      )
    );
    expect(jni).not.toMatch(
      /g_diarization_instances|g_streaming_diarization_instances|LookupDiarization|LookupStreamingDiarization/
    );
  });

  it('no init default or clamp literal lives in a bridge', () => {
    const literals =
      /\bnumThreads\b[^\n]*\b1\b|"cpu"|coerceAtLeast|MAX\(1|\b0\.5f?\b|\b500(\.0)?\b|\b300(\.0)?\b|1e6|1000\.0|\b11\b/;
    const initKotlin = kotlin.slice(
      kotlin.indexOf('fun initializeDiarization('),
      kotlin.indexOf('fun diarizeOffline(')
    );
    const initStreamingKotlin = kotlin.slice(
      kotlin.indexOf('fun initializeStreamingDiarization('),
      kotlin.indexOf('fun startStreamingDiarizationPipeline(')
    );
    expect(strip(initKotlin)).not.toMatch(literals);
    expect(strip(initStreamingKotlin)).not.toMatch(literals);
    expect(
      strip(
        iosOffline.slice(
          iosOffline.indexOf('- (void)initializeDiarization:'),
          iosOffline.indexOf('- (void)diarizeOffline:')
        )
      )
    ).not.toMatch(literals);
    expect(
      strip(
        iosStreaming.slice(
          iosStreaming.indexOf('- (void)initializeStreamingDiarization:'),
          iosStreaming.indexOf('- (void)startStreamingDiarizationPipeline:')
        )
      )
    ).not.toMatch(literals);
    expect(strip(tsOffline)).not.toMatch(/numThreads[^\n]*\b1\b|'cpu'/);
    expect(strip(tsStreaming)).not.toMatch(
      /\?\?\s*(0\.5|11|500|-1)\b|\?\?\s*0\b/
    );
  });

  it('Kotlin forwards the options through typedOptionMap in one native call per engine', () => {
    expect(kotlin.match(/typedOptionMap\(options\)/g)?.length).toBe(2);
    expect(kotlin).toMatch(
      /private external fun nativeInitializeDiarization\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*quiesce: Runnable,\s*\)/
    );
    expect(kotlin).toMatch(
      /private external fun nativeInitializeStreamingDiarization\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*quiesce: Runnable,\s*\)/
    );
  });

  it('iOS and Android resolve through the same C++ entries', () => {
    expect(iosOffline).toContain('ResolveDiarizationInit(');
    expect(jni).toContain('sherpaonnx::ResolveDiarizationInit');
    expect(iosStreaming).toContain('ResolveStreamingDiarizationInit(');
    expect(jni).toContain('sherpaonnx::ResolveStreamingDiarizationInit');
  });

  it('every use goes through the native lease registries; the embedding model stays on the shared runner cache', () => {
    expect(iosOffline).toMatch(
      /SoReinitGuarded\(\s*DiarizationOfflineEngines\(\),/
    );
    expect(iosOffline).toMatch(
      /SoRemoveOrReject\([^;]*?\bDiarizationOfflineEngines\(\),/
    );
    expect(iosStreaming).toMatch(
      /SoReinitGuarded\(\s*DiarizationStreamingEngines\(\),/
    );
    expect(iosStreaming).toMatch(
      /SoRemoveOrReject\([^;]*?\bDiarizationStreamingEngines\(\),/
    );
    expect(jni.match(/JniInitializeEngine</g)?.length).toBe(2);
    expect(jni).toContain('JniUnloadEngine(env, g_diar_offline');
    expect(jni).toContain('JniUnloadEngine(env, g_diar_streaming');
    // No extractor / manager instance ids: the session keeps SpeakerEmbeddingRunner::Acquire.
    expect(
      read('android/src/main/cpp/diarization/diarization-session.cpp')
    ).toContain('embedding_.Acquire(');
    expect(`${jni}${iosOffline}${iosStreaming}`).not.toMatch(
      /SpeakerEmbeddingExtractors|SpeakerEmbeddingManagers/
    );
  });

  it('a streaming worker ends quietly as stopped when its engine is destroyed or re-initialized', () => {
    expect(worker).toMatch(/DIARIZATION_INSTANCE_NOT_FOUND/);
    expect(worker).toContain('StreamingPipelineRegistry.noteStopped');
    expect(iosWorker).toContain('wrapper_.reset()');
  });

  it('the bridges write no init or instance code of their own (the C++ code row does)', () => {
    const codes =
      /DIARIZATION_(INVALID_ARGUMENT|INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|NOT_INITIALIZED)/;
    const initIos = iosOffline.slice(
      iosOffline.indexOf('- (void)initializeDiarization:'),
      iosOffline.indexOf('- (void)diarizeOffline:')
    );
    const initIosStreaming = iosStreaming.slice(
      iosStreaming.indexOf('- (void)initializeStreamingDiarization:'),
      iosStreaming.indexOf('- (void)startStreamingDiarizationPipeline:')
    );
    expect(strip(jni)).not.toMatch(codes);
    expect(strip(initIos)).not.toMatch(codes);
    expect(strip(initIosStreaming)).not.toMatch(codes);
    expect(strip(iosStreaming)).not.toMatch(
      /DIARIZATION_(NOT_INITIALIZED|INSTANCE_NOT_FOUND)/
    );
    expect(read(OFFLINE_ROWS)).toMatch(/kDiarizationCodes\{/);
  });
});
