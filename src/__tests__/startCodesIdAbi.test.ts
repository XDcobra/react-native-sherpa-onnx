import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

const cppSource = read('android/src/main/cpp/common/LiveStartCodes.h');
const kotlinSource = read(
  'android/src/main/java/com/sherpaonnx/errors/StartCodesId.kt'
);

/** Enumerators of the C++ `StartCodesId` in declaration order, without `Count`. */
function cppIds(): string[] {
  const body = /enum class StartCodesId : int \{([\s\S]*?)\};/.exec(
    cppSource
  )?.[1];
  if (!body) throw new Error('StartCodesId enum not found');
  const all = body
    .split(',')
    .map((s) => s.trim())
    .filter(Boolean);
  expect(all[all.length - 1]).toBe('Count');
  return all.slice(0, -1);
}

/** `kXxx` entries of the `kTables` array in order. */
function cppTables(): string[] {
  const body = /kTables\[\] = \{([\s\S]*?)\};/.exec(cppSource)?.[1];
  if (!body) throw new Error('kTables not found');
  return [...body.matchAll(/&k(\w+)/g)].map((m) => m[1]!);
}

/** `const val Name: Int = N` entries of the Kotlin mirror. */
function kotlinIds(): { name: string; value: number }[] {
  return [...kotlinSource.matchAll(/const val (\w+): Int = (\d+)/g)]
    .map((m) => ({ name: m[1]!, value: Number(m[2]) }))
    .filter((e) => e.name !== 'COUNT');
}

describe('StartCodesId ABI between C++ and Kotlin', () => {
  it('the Kotlin mirror lists the same names in the same order with matching values', () => {
    const cpp = cppIds();
    const kt = kotlinIds();
    expect(kt.map((e) => e.name)).toEqual(cpp);
    expect(kt.map((e) => e.value)).toEqual(cpp.map((_, i) => i));
  });

  it('the Kotlin COUNT equals the number of C++ ids', () => {
    const count = /const val COUNT: Int = (\d+)/.exec(kotlinSource)?.[1];
    expect(Number(count)).toBe(cppIds().length);
  });

  it('kTables has one table per id in the enum order', () => {
    expect(cppTables()).toEqual(cppIds());
  });
});

const bufAccessSource = read('android/src/main/cpp/common/BufAccess.h');
const wireSource = read('android/src/main/cpp/common/LiveStartWire.h');
const liveStartKotlin = read(
  'android/src/main/java/com/sherpaonnx/livePipeline/LiveStart.kt'
);

/** Enumerators of a C++ `enum class <name> : uint8_t { ... }` in BufAccess.h, in order. */
function cppEnum(name: string): string[] {
  const body = new RegExp(
    `enum class ${name} : uint8_t \\{([\\s\\S]*?)\\};`
  ).exec(bufAccessSource)?.[1];
  if (!body) throw new Error(`enum ${name} not found`);
  return body
    .replace(/\/\*[\s\S]*?\*\/|\/\/.*$/gm, '')
    .split(',')
    .map((s) => s.trim())
    .filter(Boolean);
}

/** `const val NAME: Int = N` of a Kotlin `internal object <name>` in LiveStart.kt. */
function kotlinObject(name: string): { name: string; value: number }[] {
  const body = new RegExp(`internal object ${name} \\{([\\s\\S]*?)\\n\\}`).exec(
    liveStartKotlin
  )?.[1];
  if (!body) throw new Error(`object ${name} not found`);
  return [...body.matchAll(/const val (\w+): Int = (\d+)/g)].map((m) => ({
    name: m[1]!,
    value: Number(m[2]),
  }));
}

/** CamelCase C++ enumerator to the Kotlin constant name (LiveAudio -> LIVE_AUDIO). */
const upperSnake = (s: string) =>
  s.replace(/([a-z])([A-Z])/g, '$1_$2').toUpperCase();

/** `inline constexpr <type> <name> = <n>;` of LiveStartWire.h. */
function wireConst(name: string): number {
  const m = new RegExp(`${name} = (\\d+);`).exec(wireSource);
  if (!m) throw new Error(`${name} not found`);
  return Number(m[1]);
}

/** `const val <name>: Int = <n>` anywhere in LiveStart.kt. */
function kotlinConst(name: string): number {
  const m = new RegExp(`const val ${name}: Int = (\\d+)`).exec(liveStartKotlin);
  if (!m) throw new Error(`${name} not found`);
  return Number(m[1]);
}

describe('LiveStart row ABI between C++ and Kotlin', () => {
  it.each([
    ['BufKind', 'LiveBufKind'],
    ['Role', 'LiveBufRole'],
    ['Need', 'LiveBufNeed'],
  ])('the Kotlin %s mirror (%s) has the C++ values', (cppName, ktName) => {
    // BufKind::Invalid is only what an out-of-range lease index answers; never sent.
    const cpp = cppEnum(cppName).filter((e) => e !== 'Invalid');
    const kt = kotlinObject(ktName);
    expect(kt.map((e) => e.name)).toEqual(cpp.map(upperSnake));
    expect(kt.map((e) => e.value)).toEqual(cpp.map((_, i) => i));
  });

  it('the row layout and flags match LiveStartWire.h', () => {
    expect(kotlinConst('SPEC_STRIDE')).toBe(wireConst('kSpecStride'));
    expect(kotlinConst('RESULT_STRIDE')).toBe(wireConst('kResultStride'));
    expect(kotlinConst('FLAG_CURSOR')).toBe(wireConst('kFlagCursor'));
    expect(kotlinConst('FLAG_OPTIONAL')).toBe(wireConst('kFlagOptional'));
    expect(kotlinConst('FLAG_PIN')).toBe(wireConst('kFlagPin'));
    expect(kotlinConst('FLAG_ACCEPT_OFFLINE')).toBe(
      wireConst('kFlagAcceptOffline')
    );
    // Column order: kind, role, need, rate, channels, flags, rate-of, start time bits.
    const cols = [
      'kColKind',
      'kColRole',
      'kColNeed',
      'kColSampleRate',
      'kColChannels',
      'kColFlags',
      'kColRateOf',
      'kColStartUs',
    ].map(wireConst);
    expect(cols).toEqual([0, 1, 2, 3, 4, 5, 6, 7]);
    expect(wireSource).not.toContain('kColCodes');
    const pack = /out\[row\] = b\.kind[\s\S]*?out\[row \+ 7\] = [^\n]+/.exec(
      liveStartKotlin
    )?.[0];
    expect(pack).toBeDefined();
    const order = [
      ...pack!.matchAll(/out\[row(?: \+ (\d))?\] = ([^\n]+)/g),
    ].map((m) => [Number(m[1] ?? 0), m[2]!.trim()] as const);
    expect(order.map(([i]) => i)).toEqual([0, 1, 2, 3, 4, 5, 6, 7]);
    expect(order[0]![1]).toBe('b.kind.toLong()');
    expect(order[1]![1]).toBe('b.role.toLong()');
    expect(order[2]![1]).toBe('b.need.toLong()');
    expect(order[3]![1]).toContain('sampleRates');
    expect(order[4]![1]).toBe('b.channels.toLong()');
    expect(order[5]![1]).toContain('flagsOf(b)');
    expect(order[6]![1]).toBe('b.rateOf.toLong()');
    expect(order[7]![1]).toContain('toRawBits()');
    // Result columns: cursor, rate, kind, pin, start sample.
    expect(
      [
        'kResCursor',
        'kResSampleRate',
        'kResKind',
        'kResPin',
        'kResStartSample',
      ].map(wireConst)
    ).toEqual(
      [
        'RES_CURSOR',
        'RES_SAMPLE_RATE',
        'RES_KIND',
        'RES_PIN',
        'RES_START_SAMPLE',
      ].map(kotlinConst)
    );
  });
});
