/**
 * Every shared C++ source an iOS bridge needs is compiled by the pod. A bridge under ios/** that
 * includes a shared header (android/src/main/cpp/**) links against the .cpp of that header (the
 * same-named source, and the *-init / *-registry / *-wrapper sources of the same directory), so
 * each of those sources must be matched by a source_files glob of SherpaOnnx.podspec and not by
 * an exclude_files glob. A source listed by hand (one file instead of a directory glob) is how a
 * second source of a core was once left out of the pod and failed to link on iOS only.
 */
import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

function walk(dir: string, out: string[] = []): string[] {
  for (const e of fs.readdirSync(path.join(root, dir), {
    withFileTypes: true,
  })) {
    const p = `${dir}/${e.name}`;
    if (e.isDirectory()) {
      if (e.name !== 'Frameworks' && e.name !== 'build') walk(p, out);
    } else if (e.isFile()) out.push(p);
  }
  return out;
}

/** A CocoaPods glob (`**`, `*`, `{a,b}`) as a regular expression. */
export function globToRegExp(glob: string): RegExp {
  let re = '';
  for (let i = 0; i < glob.length; i++) {
    const c = glob[i]!;
    if (c === '*' && glob[i + 1] === '*') {
      if (glob[i + 2] === '/') {
        re += '(?:.*/)?';
        i += 2;
      } else {
        re += '.*';
        i += 1;
      }
    } else if (c === '*') re += '[^/]*';
    else if (c === '{') re += '(?:';
    else if (c === '}') re += ')';
    else if (c === ',') re += '|';
    else if (c === '\\') {
      i++;
      re += (glob[i] ?? '').replace(/[.*+?^${}()|[\]\\/]/g, '\\$&');
    } else re += c.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
  }
  return new RegExp(`^${re}$`);
}

/** The quoted strings of `s.<name> = [ ... ]` in the podspec. */
function podList(spec: string, name: string): string[] {
  const at = spec.indexOf(`s.${name} = [`);
  if (at < 0) return [];
  const end = spec.indexOf('\n  ]', at);
  return spec
    .slice(at, end)
    .split('\n')
    .filter((l) => !l.trim().startsWith('#'))
    .flatMap((l) => [...l.matchAll(/"([^"]+)"/g)].map((m) => m[1]!));
}

const CPP = 'android/src/main/cpp';

describe('podspec compiles every shared source an iOS bridge includes', () => {
  const spec = read('SherpaOnnx.podspec');
  const include = podList(spec, 'source_files').map(globToRegExp);
  const exclude = podList(spec, 'exclude_files').map(globToRegExp);
  const compiled = (f: string) =>
    include.some((r) => r.test(f)) && !exclude.some((r) => r.test(f));

  it('matches the globs the way CocoaPods does', () => {
    expect(globToRegExp('a/**/*.{h,cpp}').test('a/b/c/x.cpp')).toBe(true);
    expect(globToRegExp('a/**/*.{h,cpp}').test('a/x.h')).toBe(true);
    expect(globToRegExp('a/*.cpp').test('a/b/x.cpp')).toBe(false);
    expect(globToRegExp('a/x.cpp').test('a/y.cpp')).toBe(false);
  });

  it('every shared header an iOS file includes has its init / registry / wrapper source in the pod', () => {
    const shared = walk(CPP).filter((f) => /\.(h|hpp|cpp)$/.test(f));
    const byBase = new Map<string, string[]>();
    for (const f of shared) {
      const b = path.basename(f);
      byBase.set(b, [...(byBase.get(b) ?? []), f]);
    }
    const bridges = walk('ios').filter((f) => /\.(mm|m|h|hpp|cpp)$/.test(f));
    const sources = new Set<string>();
    for (const f of bridges) {
      for (const m of read(f).matchAll(/#\s*include\s+"([^"]+\.(?:h|hpp))"/g)) {
        for (const header of byBase.get(path.basename(m[1]!)) ?? []) {
          const dir = path.dirname(header);
          const stem = path.basename(header).replace(/\.(h|hpp)$/, '');
          for (const c of shared) {
            if (path.dirname(c) !== dir || !c.endsWith('.cpp')) continue;
            const name = path.basename(c);
            if (
              name === `${stem}.cpp` ||
              /(-init|-registry|-wrapper)\.cpp$/.test(name)
            ) {
              sources.add(c);
            }
          }
        }
      }
    }
    expect(sources.size).toBeGreaterThan(0);
    expect(
      sources.has(`${CPP}/separation/sherpa-onnx-separation-init.cpp`)
    ).toBe(true);
    const jniOnly = (c: string) => c.startsWith(`${CPP}/jni/`);
    const missing = [...sources]
      .filter((c) => !jniOnly(c) && !compiled(c))
      .sort();
    expect(missing).toEqual([]);
  });
});
