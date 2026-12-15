/**
 * The instance code of a use without a usable engine has ONE source: the module's C++ code row
 * (`SoModuleCodes k<Mod>Codes{...}.instanceNotFound`), which the shared C++ and the iOS bridges read.
 * Kotlin cannot read the row at run time without a JNI hop on every rejection, so its constants (the
 * false-commit rejection of a live start, the fallback of a streaming worker) are guarded here: every
 * `<MOD>_INSTANCE_NOT_FOUND` literal in the Kotlin sources and in the native sources outside the code
 * rows must be the `instanceNotFound` entry of some code row. A renamed or misspelled code fails here
 * instead of rejecting with a code nothing else knows.
 */
import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');

function walk(dir: string, exts: string[], out: string[] = []): string[] {
  for (const entry of fs.readdirSync(path.join(root, dir), {
    withFileTypes: true,
  })) {
    const rel = `${dir}/${entry.name}`;
    if (entry.isDirectory()) walk(rel, exts, out);
    else if (exts.some((e) => entry.name.endsWith(e))) out.push(rel);
  }
  return out;
}
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

/** `instanceNotFound` of every `SoModuleCodes k...Codes{ ... }` row (the sixth entry). */
function codeRows(): Set<string> {
  const rows = new Set<string>();
  for (const file of walk('android/src/main/cpp', ['.h'])) {
    const src = read(file);
    for (const m of src.matchAll(/SoModuleCodes\s+k\w+Codes\s*\{([^}]*)\}/g)) {
      const strings = [...m[1]!.matchAll(/"([A-Z_]+)"/g)].map((s) => s[1]!);
      if (
        strings.length !== 7 ||
        !strings[6]!.endsWith('_DESTROY_FAILED') ||
        strings[6] !==
          strings[5]!.replace(/_INSTANCE_NOT_FOUND$/, '_DESTROY_FAILED')
      ) {
        throw new Error(`Incomplete lifecycle code row in ${file}`);
      }
      rows.add(strings[5]!);
    }
  }
  return rows;
}

describe('instance codes come from the C++ code rows', () => {
  const rows = codeRows();

  it('finds the code rows', () => {
    expect(rows.size).toBeGreaterThanOrEqual(12);
    for (const code of rows) expect(code).toMatch(/_INSTANCE_NOT_FOUND$/);
  });

  // Codes that are not the instance code of an engine module's row: the speaker identification live
  // pipeline answers for a pair of engines (extractor + manager) under its own module prefix, and
  // the segmentation policy names its punctuation-engine lookup failure.
  const NOT_A_ROW = new Set([
    'SPEAKER_IDENTIFICATION_INSTANCE_NOT_FOUND',
    'SEGMENTATION_POLICY_PUNCTUATION_INSTANCE_NOT_FOUND',
  ]);

  it('every Kotlin <MOD>_INSTANCE_NOT_FOUND literal is the instance code of a row', () => {
    const offenders: string[] = [];
    for (const file of walk('android/src/main/java', ['.kt'])) {
      for (const m of read(file).matchAll(/"([A-Z_]+_INSTANCE_NOT_FOUND)"/g)) {
        if (!rows.has(m[1]!) && !NOT_A_ROW.has(m[1]!)) {
          offenders.push(`${file}: ${m[1]}`);
        }
      }
    }
    expect(offenders).toEqual([]);
  });

  it('no native source writes an instance code literal outside a code row or a core status constant', () => {
    // The core status constants (`kErrInstanceNotFound` of the diarization and speaker embedding
    // cores) are the codes of their engines' statuses; each must equal the row.
    const CORE_STATUS_FILES = new Set([
      'android/src/main/cpp/diarization/diarization-types.h',
      'android/src/main/cpp/speaker-embedding/speaker-embedding-types.h',
    ]);
    const offenders: string[] = [];
    for (const file of walk('android/src/main/cpp', ['.cpp', '.h'])) {
      const src = read(file).replace(/\/\/[^\n]*|\/\*[\s\S]*?\*\//g, '');
      if (/SoModuleCodes\s+k\w+Codes/.test(src)) continue; // the row itself
      for (const m of src.matchAll(/"([A-Z_]+_INSTANCE_NOT_FOUND)"/g)) {
        if (NOT_A_ROW.has(m[1]!)) continue;
        if (CORE_STATUS_FILES.has(file)) {
          expect(rows.has(m[1]!)).toBe(true);
          continue;
        }
        offenders.push(`${file}: ${m[1]}`);
      }
    }
    expect(offenders).toEqual([]);
  });
});
