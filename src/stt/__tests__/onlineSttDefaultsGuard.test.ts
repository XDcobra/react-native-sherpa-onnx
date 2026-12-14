/**
 * The streaming STT / KWS defaults the TS docs state (streamingTypes.ts, kws/types.ts) equal the
 * shared C++ defaults (sherpa-onnx-online-stt-init-defaults.h, sherpa-onnx-kws-init-defaults.h),
 * which both bridges use. A default changed on one side only fails here instead of drifting
 * again, and no bridge (Kotlin, ObjC++, the TS bridge builders, the pipeline workers) keeps a
 * literal of its own.
 */
import { existsSync, readFileSync } from 'fs';
import { join } from 'path';
import {
  expectInitBridgeKeysMatch,
  expectInitDefaultsMatch,
} from '../../../test/jest/initDefaultsGuard';

const ROOT = join(__dirname, '..', '..', '..');
const read = (p: string) => readFileSync(join(ROOT, p), 'utf8');

const HEADER = read(
  'android/src/main/cpp/stt/sherpa-onnx-online-stt-init-defaults.h'
);
const KWS_HEADER = read(
  'android/src/main/cpp/kws/sherpa-onnx-kws-init-defaults.h'
);
const TYPES = read('src/stt/streamingTypes.ts');
const KWS_TYPES = read('src/kws/types.ts');

/** The doc comment right above `name?:` in a TS source. */
function docOf(source: string, name: string): string {
  const at = source.search(new RegExp(`^\\s+${name}\\??:`, 'm'));
  expect(at).toBeGreaterThan(-1);
  const start = source.lastIndexOf('/**', at);
  return source.slice(start, at);
}

function headerConst(name: string): string {
  const m = HEADER.match(new RegExp(`${name}\\s*=\\s*([^;]+);`));
  expect(m).not.toBeNull();
  return (m as RegExpMatchArray)[1]!.trim();
}

const num = (s: string) => parseFloat(s.replace(/f$/, ''));

describe('online STT init defaults: TS docs equal the C++ defaults', () => {
  it('scalar defaults: the TS option docs and the docs page state the native defaults', () => {
    expectInitDefaultsMatch({
      header: 'android/src/main/cpp/stt/sherpa-onnx-online-stt-init-defaults.h',
      types: 'src/stt/streamingTypes.ts',
      docSection: {
        path: 'docs/stt-streaming.md',
        heading: '### `createStreamingStt(options)`',
      },
      keyMap: {
        enableEndpoint: 'kEnableEndpoint',
        decodingMethod: 'kDecodingMethod',
        maxActivePaths: 'kMaxActivePaths',
        hotwordsScore: 'kHotwordsScore',
        numThreads: 'kNumThreads',
        provider: 'kProvider',
        debug: 'kDebug',
        dither: 'kDither',
        blankPenalty: 'kBlankPenalty',
      },
    });
  });

  it('the codegen spec, the iOS put-list and the native option keys are one set', () => {
    expectInitBridgeKeysMatch({
      codegenSpec: {
        path: 'src/NativeSherpaOnnx.ts',
        typeName: 'StreamingSttInitBridgeOptions',
      },
      rows: {
        path: 'android/src/main/cpp/stt/sherpa-onnx-online-stt-init.h',
        tableName: 'kOnlineSttInitRows',
      },
      ios: {
        path: 'ios/stt/bridge/SherpaOnnx+OnlineSTT.mm',
        method: 'initializeStreamingStt',
      },
    });
  });

  it('endpoint rule defaults', () => {
    const doc = docOf(TYPES, 'endpointConfig');
    const rules: Array<[string, RegExp]> = [
      ['kRule1', /rule1:\s*([\d.]+)s/],
      ['kRule2', /rule2:\s*([\d.]+)s/],
      ['kRule3', /rule3:\s*([\d.]+)s/],
    ];
    for (const [name, re] of rules) {
      const m = doc.match(re);
      expect(m).not.toBeNull();
      const row = headerConst(name)
        .replace(/[{}]/g, '')
        .split(',')
        .map((s) => s.trim());
      // {mustContainNonSilence, minTrailingSilenceSeconds, minUtteranceLengthSeconds}
      const seconds = name === 'kRule3' ? num(row[2]!) : num(row[1]!);
      expect(parseFloat((m as RegExpMatchArray)[1]!)).toBe(seconds);
    }
    // "rule2: 1.4s + speech": only rule 2 requires speech.
    expect(doc).toMatch(/rule2: [\d.]+s \+ speech/);
    expect(headerConst('kRule1')).toMatch(/^\{false/);
    expect(headerConst('kRule2')).toMatch(/^\{true/);
    expect(headerConst('kRule3')).toMatch(/^\{false/);
  });

  it('pipeline chunk sizes', () => {
    expect(docOf(TYPES, 'chunkSize')).toContain(
      `Default: ${headerConst('kOnlineSttChunkSizeDefault')}`
    );
    const kws = KWS_HEADER.match(/kKwsChunkSizeDefault\s*=\s*(\d+)/);
    expect(kws).not.toBeNull();
    expect(docOf(KWS_TYPES, 'chunkSize')).toContain(
      `default is ${(kws as RegExpMatchArray)[1]}`
    );
  });

  it('KWS init scalar defaults', () => {
    const kwsConst = (name: string) => {
      const m = KWS_HEADER.match(new RegExp(`${name}\\s*=\\s*([^;]+);`));
      expect(m).not.toBeNull();
      return (m as RegExpMatchArray)[1]!.trim().replace(/"/g, '');
    };
    const docDefaultOf = (name: string) => {
      const m = docOf(KWS_TYPES, name).match(
        /[Dd]efaults? (?:to )?`?'?([\w.]+)/
      );
      expect(m).not.toBeNull();
      return (m as RegExpMatchArray)[1]!;
    };
    expect(num(docDefaultOf('keywordsScore'))).toBe(
      num(kwsConst('kKeywordsScore'))
    );
    expect(num(docDefaultOf('keywordsThreshold'))).toBe(
      num(kwsConst('kKeywordsThreshold'))
    );
    expect(num(docDefaultOf('numTrailingBlanks'))).toBe(
      num(kwsConst('kNumTrailingBlanks'))
    );
    expect(num(docDefaultOf('maxActivePaths'))).toBe(
      num(kwsConst('kMaxActivePaths'))
    );
    expect(num(docDefaultOf('numThreads'))).toBe(num(kwsConst('kNumThreads')));
    expect(docOf(KWS_TYPES, 'provider')).toContain(
      `default \`'${kwsConst('kProvider')}'\``
    );
  });

  it('the bridges keep no default of their own', () => {
    const online = [
      'android/src/main/java/com/sherpaonnx/stt/facade/SherpaOnnxOnlineSttHelper.kt',
      'android/src/main/java/com/sherpaonnx/stt/pipeline/SttPipelineWorker.kt',
      'ios/stt/bridge/SherpaOnnx+OnlineSTT.mm',
      'ios/stt/pipeline/SttPipelineWorker.h',
      'ios/stt/pipeline/SttPipelineWorker.mm',
    ]
      .map(read)
      .join('\n');
    expect(online).not.toMatch(/greedy_search|2\.4f|1\.4f|1\.2f|\b6400\b/);
    const kws = [
      'android/src/main/java/com/sherpaonnx/kws/facade/SherpaOnnxKwsHelper.kt',
      'android/src/main/java/com/sherpaonnx/kws/pipeline/KwsStreamingPipelineWorker.kt',
      'ios/kws/bridge/SherpaOnnx+KeywordSpotting.mm',
      'ios/kws/pipeline/KwsStreamingPipelineWorker.h',
      'ios/kws/pipeline/KwsStreamingPipelineWorker.mm',
      'src/kws/kwsNativeBridge.ts',
    ]
      .map(read)
      .join('\n');
    expect(kws).not.toMatch(/\b1600\b|\b1\.5f?\b|\b0\.25f?\b/);
    // The pipeline workers take the already resolved chunk size: no default argument.
    expect(
      read(
        'android/src/main/java/com/sherpaonnx/stt/pipeline/SttPipelineWorker.kt'
      )
    ).toMatch(/private val chunkSize: Int,/);
    expect(read('ios/stt/pipeline/SttPipelineWorker.h')).not.toMatch(
      /chunkSize_\s*=\s*\d/
    );
    expect(read('ios/kws/pipeline/KwsStreamingPipelineWorker.h')).not.toMatch(
      /chunkSize_\s*=\s*\d/
    );
  });

  it('Kotlin forwards the init options without a key list or a parser, in one native call', () => {
    expect(
      existsSync(
        join(
          ROOT,
          'android/src/main/java/com/sherpaonnx/stt/config/OnlineSttInitOptionsParser.kt'
        )
      )
    ).toBe(false);
    const kotlin = read(
      'android/src/main/java/com/sherpaonnx/stt/facade/SherpaOnnxOnlineSttHelper.kt'
    );
    expect(kotlin).toContain('typedOptionMap(options, setOf("modelPaths"))');
    expect(kotlin).not.toMatch(
      /SCALAR_KEYS|rule1MinTrailingSilenceMs|nativeInitializeCustom|ModelPathValidationNative|OnlineSttInitOptionsParser/
    );
    expect(kotlin).toMatch(
      /private external fun nativeInitialize\(\s*instanceId: String,\s*options: HashMap<String, Any>,\s*modelPaths: HashMap<String, Any>\?,\s*quiesce: Runnable,\s*\)/
    );
  });

  it('every use goes through the native lease registry; no gate, no instance map, no code of the bridge', () => {
    const kotlin = read(
      'android/src/main/java/com/sherpaonnx/stt/facade/SherpaOnnxOnlineSttHelper.kt'
    );
    const jni = read(
      'android/src/main/cpp/jni/stt/sherpa-onnx-online-stt-jni.cpp'
    );
    const ios = read('ios/stt/bridge/SherpaOnnx+OnlineSTT.mm');
    expect(ios).toContain('g_online_stt_engines.reinit(');
    expect(ios).toContain('g_online_stt_engines.remove(');
    expect(jni).toContain('g_online_stt.reinit(');
    expect(jni).toContain('g_online_stt.remove(');
    expect(ios).toContain('ResolveOnlineSttInit(');
    expect(jni).toContain('ResolveOnlineSttInit(');
    expect(`${kotlin}\n${ios}\n${jni}`).not.toMatch(
      /NativeInstanceGate|gateKey|ConcurrentHashMap<String, OnlineSttInstance>|g_online_stt_instances|getOnlineSttInstance|OnlineSttInitRequest/
    );
    const codes =
      /STT_(INVALID_ARGUMENT|INIT_FAILED|PROVIDER_FAILED|INSTANCE_BUSY|INSTANCE_NOT_FOUND|NOT_INITIALIZED|PIPELINE_INSTANCE_NOT_FOUND)/;
    const strip = (src: string) =>
      src.replace(/\/\/[^\n]*|\/\*[\s\S]*?\*\//g, '');
    expect(strip(kotlin)).not.toMatch(codes);
    expect(strip(jni)).not.toMatch(codes);
    // The init, destroy and instance paths (the pipeline start keeps its own argument codes).
    const iosInit = ios.slice(
      ios.indexOf('- (void)initializeStreamingStt:'),
      ios.indexOf('- (void)startSttPipeline:')
    );
    expect(strip(iosInit)).not.toMatch(codes);
    expect(ios).not.toMatch(/STT_PIPELINE_INSTANCE_NOT_FOUND/);
  });
});
