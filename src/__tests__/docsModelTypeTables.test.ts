/**
 * The `modelType` tables of the module docs (the table whose header starts with
 * "| `modelType` | Required files") against the native model-kind table
 * (android/src/main/cpp/jni/model_detect/common/sherpa-onnx-model-kinds.inc.h): every canonical
 * kind of a module is listed in its docs, and the docs list nothing the native side does not know
 * (a canonical kind or one of its aliases; `auto` is a mode, not a kind). The public
 * `*_MODEL_TYPES` arrays are offered by the docs as well.
 */
import { readFileSync } from 'fs';
import { join } from 'path';
import { AUDIO_TAGGING_MODEL_TYPES } from '../audio-tagging/types';
import { ALIGNMENT_MODEL_TYPES } from '../alignment/types';
import { DIARIZATION_MODEL_TYPES } from '../diarization/types';
import { STREAMING_DIARIZATION_MODEL_TYPES } from '../diarization/streamingTypes';
import { ENHANCEMENT_MODEL_TYPES } from '../enhancement/types';
import { KWS_MODEL_TYPES } from '../kws/types';
import { LANGUAGE_ID_MODEL_TYPES } from '../language-identification/types';
import { OCR_MODEL_TYPES } from '../ocr/types';
import { PUNCTUATION_MODEL_TYPES } from '../punctuation/types';
import { STREAMING_PUNCTUATION_MODEL_TYPES } from '../punctuation/streamingTypes';
import { SEPARATION_MODEL_TYPES } from '../separation/types';
import { SPEAKER_EMBEDDING_MODEL_TYPES } from '../speaker-embedding/types';
import { STREAMING_STT_MODEL_TYPES } from '../stt/streamingTypes';
import { STT_MODEL_TYPES } from '../stt/types';
import { TTS_MODEL_TYPES } from '../tts/types';
import { VAD_MODEL_TYPES } from '../vad/types';

const root = join(__dirname, '..', '..');
const read = (p: string) => readFileSync(join(root, p), 'utf8');

type Kinds = { canonical: string[]; aliases: string[] };

function parseKinds(): Map<string, Kinds> {
  const lines = read(
    'android/src/main/cpp/jni/model_detect/common/sherpa-onnx-model-kinds.inc.h'
  ).split('\n');
  const tables = new Map<string, Kinds>();
  for (let i = 0; i < lines.length; i++) {
    const head = /^#define SO_([A-Z_]+)_(KINDS|ALIASES)\(X, E\)(.*)$/.exec(
      lines[i]!
    );
    if (!head) continue;
    let body = head[3]!;
    while (body.trimEnd().endsWith('\\')) {
      i++;
      body += '\n' + lines[i]!;
    }
    const table = tables.get(head[1]!) ?? { canonical: [], aliases: [] };
    if (head[2] === 'KINDS') {
      for (const m of body.matchAll(/X\(E, \w+, "([^"]+)", "[^"]+"\)/g)) {
        table.canonical.push(m[1]!);
      }
    } else {
      for (const m of body.matchAll(/X\(E, "([^"]+)", \w+\)/g)) {
        table.aliases.push(m[1]!);
      }
    }
    tables.set(head[1]!, table);
  }
  return tables;
}

/** The backticked identifiers in the first column of the modelType table of a doc. */
function docTypes(file: string): Set<string> {
  const lines = read(`docs/${file}`).split('\n');
  const start = lines.findIndex((l) =>
    /^\| `modelType` \| (Required files|Required) /.test(l)
  );
  expect([file, start >= 0]).toEqual([file, true]);
  const types = new Set<string>();
  for (let i = start + 2; i < lines.length && lines[i]!.startsWith('|'); i++) {
    const firstColumn = lines[i]!.split('|')[1] ?? '';
    for (const m of firstColumn.matchAll(/`([a-z0-9_-]+)`/g)) {
      types.add(m[1]!);
    }
  }
  types.delete('auto');
  return types;
}

const concrete = (list: readonly string[]) => list.filter((t) => t !== 'auto');

// A native table, the docs that carry its modelType table(s), the TS arrays of the module.
const GROUPS: Array<{
  table: string;
  docs: string[];
  lists: Array<readonly string[]>;
}> = [
  {
    table: 'STT',
    docs: ['stt-offline.md'],
    lists: [STT_MODEL_TYPES],
  },
  {
    table: 'ONLINE_STT',
    docs: ['stt-streaming.md'],
    lists: [STREAMING_STT_MODEL_TYPES],
  },
  { table: 'TTS', docs: ['tts-offline.md'], lists: [TTS_MODEL_TYPES] },
  {
    table: 'ENHANCEMENT',
    docs: ['enhancement-offline.md'],
    lists: [ENHANCEMENT_MODEL_TYPES],
  },
  {
    table: 'PUNCTUATION',
    docs: ['punctuation-offline.md', 'punctuation-streaming.md'],
    lists: [PUNCTUATION_MODEL_TYPES, STREAMING_PUNCTUATION_MODEL_TYPES],
  },
  { table: 'VAD', docs: ['vad-streaming.md'], lists: [VAD_MODEL_TYPES] },
  {
    table: 'ALIGNMENT',
    docs: ['alignment-offline.md'],
    lists: [ALIGNMENT_MODEL_TYPES],
  },
  { table: 'OCR', docs: ['ocr-offline.md'], lists: [OCR_MODEL_TYPES] },
  {
    table: 'SEPARATION',
    docs: ['separation-offline.md'],
    lists: [SEPARATION_MODEL_TYPES],
  },
  {
    table: 'SPEAKER_EMBEDDING',
    docs: ['speaker-identification-offline.md'],
    lists: [SPEAKER_EMBEDDING_MODEL_TYPES],
  },
  {
    table: 'DIARIZATION',
    docs: ['diarization-offline.md', 'diarization-streaming.md'],
    lists: [DIARIZATION_MODEL_TYPES, STREAMING_DIARIZATION_MODEL_TYPES],
  },
  {
    table: 'LANGUAGE_ID',
    docs: ['language-identification-offline.md'],
    lists: [LANGUAGE_ID_MODEL_TYPES],
  },
  { table: 'KWS', docs: ['kws-streaming.md'], lists: [KWS_MODEL_TYPES] },
  {
    table: 'AUDIO_TAGGING',
    docs: ['audio-tagging-offline.md'],
    lists: [AUDIO_TAGGING_MODEL_TYPES],
  },
];

describe('docs modelType tables vs the native model-kind table', () => {
  const kinds = parseKinds();

  it('covers every native table', () => {
    expect([...kinds.keys()].sort()).toEqual(GROUPS.map((g) => g.table).sort());
  });

  for (const group of GROUPS) {
    it(`${group.table}: the docs list every kind and nothing unknown`, () => {
      const table = kinds.get(group.table)!;
      const listed = new Set<string>();
      for (const file of group.docs) {
        for (const type of docTypes(file)) listed.add(type);
      }
      const known = new Set([...table.canonical, ...table.aliases]);
      expect([...listed].filter((t) => !known.has(t))).toEqual([]);
      expect(table.canonical.filter((t) => !listed.has(t))).toEqual([]);
      for (const list of group.lists) {
        expect(concrete(list).filter((t) => !listed.has(t))).toEqual([]);
      }
    });

    if (group.docs.length > 1) {
      // A paired doc (offline / streaming) lists every kind of its own array, not just the union.
      group.docs.forEach((file, i) => {
        it(`${group.table}: ${file} lists every kind of its own array`, () => {
          const own = docTypes(file);
          expect(concrete(group.lists[i]!).filter((t) => !own.has(t))).toEqual(
            []
          );
        });
      });
    }
  }
});
