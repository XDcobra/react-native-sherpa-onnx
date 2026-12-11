import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

/**
 * The module registry of the pipeline starts: the native start tables (LiveStartCodes.h), the
 * release-check contract rows (example/src/releaseChecks.ts, `cursorStarters`) and the native
 * start methods (src/NativeSherpaOnnx.ts) list the same starters, so a new starter cannot ship
 * without a contract row.
 */
describe('live start module registry', () => {
  const codes = read('android/src/main/cpp/common/LiveStartCodes.h');
  const checks = read('example/src/releaseChecks.ts');
  const spec = read('src/NativeSherpaOnnx.ts');

  /** Modules of the native start tables; the segmentation engine attach is not a starter. */
  const nativeModules = [
    ...codes.matchAll(/StartCodes k\w+ = SO_START_CODES\("([A-Z_]+)"\)/g),
  ]
    .map((m) => m[1]!)
    .filter((m) => m !== 'SEGMENTATION');

  const rows = (() => {
    const start = checks.indexOf('function cursorStarters(): CursorStarter[]');
    const end = checks.indexOf('\n}\n', start);
    if (start < 0 || end < 0) throw new Error('cursorStarters not found');
    return checks.slice(start, end);
  })();

  it('every native start table has release-check rows and every row a native table', () => {
    const rowModules = [...rows.matchAll(/\n\s+module: '([A-Z_]+)',/g)].map(
      (m) => m[1]!
    );
    expect(nativeModules.length).toBeGreaterThanOrEqual(12);
    expect([...new Set(rowModules)].sort()).toEqual([...nativeModules].sort());
  });

  it('every native start method is driven by a release-check row', () => {
    const methods = [
      ...spec.matchAll(/^\s+(start\w*Pipeline|createPcmPlayer)\(/gm),
    ].map((m) => m[1]!);
    expect(methods.length).toBeGreaterThanOrEqual(15);
    const missing = [...new Set(methods)].filter(
      (m) => !rows.includes(`native.${m}(`)
    );
    expect(missing).toEqual([]);
  });

  it('every row declares its busy policy', () => {
    const names = [...rows.matchAll(/\n\s+name: '(\w+)',/g)].length;
    const busy = [...rows.matchAll(/\n\s+busy: '(reject|replace|none)',/g)]
      .length;
    expect(busy).toBe(names);
  });
});
