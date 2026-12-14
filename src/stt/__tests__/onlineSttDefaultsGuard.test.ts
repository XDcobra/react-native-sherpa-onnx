/**
 * The streaming STT / KWS defaults the TS docs state (streamingTypes.ts, kws/types.ts) equal the
 * shared C++ defaults (OnlineSttInitDefaults.h, KwsInitDefaults.h), which both bridges use. A
 * default changed on one side only fails here instead of drifting again.
 */
import { readFileSync } from 'fs';
import { join } from 'path';

const ROOT = join(__dirname, '..', '..', '..');
const read = (p: string) => readFileSync(join(ROOT, p), 'utf8');

const HEADER = read('android/src/main/cpp/stt/OnlineSttInitDefaults.h');
const KWS_HEADER = read('android/src/main/cpp/kws/KwsInitDefaults.h');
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

function docDefault(name: string): string {
  const m = docOf(TYPES, name).match(/Default:\s*"?(\w+(?:\.\d+)?)"?/);
  expect(m).not.toBeNull();
  return (m as RegExpMatchArray)[1]!;
}

describe('online STT init defaults: TS docs equal the C++ defaults', () => {
  it('scalar defaults', () => {
    expect(docDefault('enableEndpoint')).toBe(headerConst('kEnableEndpoint'));
    expect(docDefault('decodingMethod')).toBe(
      headerConst('kDecodingMethod').replace(/"/g, '')
    );
    expect(num(docDefault('maxActivePaths'))).toBe(
      num(headerConst('kMaxActivePaths'))
    );
    expect(num(docDefault('hotwordsScore'))).toBe(
      num(headerConst('kHotwordsScore'))
    );
    expect(num(docDefault('numThreads'))).toBe(num(headerConst('kNumThreads')));
    expect(docDefault('debug')).toBe(headerConst('kDebug'));
    expect(docOf(TYPES, 'provider')).toContain(
      `default \`${headerConst('kProvider').replace(/"/g, "'")}\``
    );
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

  it('the bridges keep no default of their own', () => {
    const bridges = [
      read(
        'android/src/main/java/com/sherpaonnx/stt/facade/SherpaOnnxOnlineSttHelper.kt'
      ),
      read(
        'android/src/main/java/com/sherpaonnx/stt/config/OnlineSttInitOptionsParser.kt'
      ),
      read('ios/stt/bridge/SherpaOnnx+OnlineSTT.mm'),
    ].join('\n');
    expect(bridges).not.toMatch(/greedy_search|2\.4f|1\.4f|1\.2f|6400/);
    expect(read('ios/kws/bridge/SherpaOnnx+KeywordSpotting.mm')).not.toMatch(
      /\b1600\b/
    );
    expect(
      read(
        'android/src/main/java/com/sherpaonnx/kws/facade/SherpaOnnxKwsHelper.kt'
      )
    ).not.toMatch(/\b1600\b/);
  });
});
