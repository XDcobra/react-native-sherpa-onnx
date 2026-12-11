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
