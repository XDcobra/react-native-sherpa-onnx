/**
 * The native model-kind table (android/src/main/cpp/jni/model_detect/common/
 * sherpa-onnx-model-kinds.inc.h) is the one list of every model kind. The public `*_MODEL_TYPES`
 * arrays of the TypeScript API must stay in step with it: every concrete TS type is a canonical
 * string or an alias of the table, and every canonical string of the table is offered by the
 * matching TS array(s).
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

const KINDS_HEADER = join(
  __dirname,
  '..',
  '..',
  'android/src/main/cpp/jni/model_detect/common/sherpa-onnx-model-kinds.inc.h'
);

type Table = { canonical: string[]; aliases: string[] };

function parseTables(): Map<string, Table> {
  const text = readFileSync(KINDS_HEADER, 'utf8');
  const tables = new Map<string, Table>();
  // A #define spans the lines that end in a backslash plus the last one.
  const lines = text.split('\n');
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

const concrete = (list: readonly string[]) => list.filter((t) => t !== 'auto');

// One macro table to the TS arrays that expose it (several where the API splits offline / streaming).
const GROUPS: Array<{
  table: string;
  lists: Array<readonly string[]>;
  /** TS-only accepted strings that the native table does not list. */
  tsOnly?: string[];
}> = [
  { table: 'STT', lists: [STT_MODEL_TYPES] },
  { table: 'ONLINE_STT', lists: [STREAMING_STT_MODEL_TYPES] },
  { table: 'TTS', lists: [TTS_MODEL_TYPES] },
  { table: 'ENHANCEMENT', lists: [ENHANCEMENT_MODEL_TYPES] },
  {
    table: 'PUNCTUATION',
    lists: [PUNCTUATION_MODEL_TYPES, STREAMING_PUNCTUATION_MODEL_TYPES],
  },
  { table: 'VAD', lists: [VAD_MODEL_TYPES] },
  { table: 'ALIGNMENT', lists: [ALIGNMENT_MODEL_TYPES] },
  { table: 'OCR', lists: [OCR_MODEL_TYPES] },
  { table: 'SEPARATION', lists: [SEPARATION_MODEL_TYPES] },
  { table: 'SPEAKER_EMBEDDING', lists: [SPEAKER_EMBEDDING_MODEL_TYPES] },
  {
    table: 'DIARIZATION',
    lists: [DIARIZATION_MODEL_TYPES, STREAMING_DIARIZATION_MODEL_TYPES],
  },
  { table: 'LANGUAGE_ID', lists: [LANGUAGE_ID_MODEL_TYPES] },
  { table: 'KWS', lists: [KWS_MODEL_TYPES] },
  { table: 'AUDIO_TAGGING', lists: [AUDIO_TAGGING_MODEL_TYPES] },
];

describe('native model-kind table vs TypeScript *_MODEL_TYPES', () => {
  const tables = parseTables();

  it('parses every table of the header', () => {
    expect([...tables.keys()].sort()).toEqual(
      GROUPS.map((g) => g.table).sort()
    );
    for (const t of tables.values()) {
      expect(t.canonical.length).toBeGreaterThan(0);
      expect(new Set(t.canonical).size).toBe(t.canonical.length);
      expect(t.canonical.every((c) => c === c.toLowerCase())).toBe(true);
      expect(t.aliases.every((a) => a === a.toLowerCase())).toBe(true);
    }
  });

  for (const group of GROUPS) {
    it(`${group.table}: TS types are native strings and the table is offered`, () => {
      const table = tables.get(group.table)!;
      const native = new Set([...table.canonical, ...table.aliases]);
      const offered = new Set<string>();
      for (const list of group.lists) {
        for (const type of concrete(list)) {
          offered.add(type);
          expect(native.has(type) || group.tsOnly?.includes(type)).toBe(true);
        }
      }
      for (const canonical of table.canonical) {
        expect(offered.has(canonical)).toBe(true);
      }
    });
  }
});
