/**
 * Wire freeze of the live text / segment events.
 *
 * The JS payload of `pipelineLiveSegmentAppended`, `pipelineLiveTextSegmentAppended` and
 * `pipelineLiveTextPartial` is built once in shared C++ (common/events) and converted to a
 * HashMap (Android) or an NSDictionary (iOS). The host tests compare both converters to the
 * lines of test/cpp/events/live_event_payload_goldens.txt; this test ties those lines to what
 * the JS listeners read (key sets and number / string types), so a key or type change on either
 * platform cannot pass unnoticed.
 */
import * as fs from 'fs';
import * as path from 'path';

const GOLDENS = path.resolve(
  __dirname,
  '..',
  '..',
  'test',
  'cpp',
  'events',
  'live_event_payload_goldens.txt'
);

type FieldKind = 'string' | 'number';

function readGoldens(): Map<string, Record<string, FieldKind>> {
  const out = new Map<string, Record<string, FieldKind>>();
  for (const line of fs.readFileSync(GOLDENS, 'utf8').split('\n')) {
    if (!line || line.startsWith('#')) continue;
    const tab = line.indexOf('\t');
    const name = line.slice(0, tab);
    const snapshot = line.slice(tab + 1);
    const fields: Record<string, FieldKind> = {};
    // Top-level `"key"=<kind>:` of a flat map; a string value may contain `,` or `=`, so the
    // strings are blanked before the keys are read.
    const flat = snapshot.replace(/s:"(?:[^"\\]|\\.)*"/g, 's:"…"');
    for (const m of flat.matchAll(/"(\w+)"=([sid]):/g)) {
      fields[m[1]!] = m[2] === 's' ? 'string' : 'number';
    }
    out.set(name, fields);
  }
  return out;
}

const SEGMENT_REQUIRED: Record<string, FieldKind> = {
  segmentBufferId: 'string',
  segmentId: 'string',
  kind: 'string',
  segmentIndex: 'number',
  totalSegments: 'number',
  sourceAudioBufferId: 'string',
  startSample: 'number',
  endSample: 'number',
  sampleRate: 'number',
  durationUs: 'number',
  reason: 'string',
  source: 'string',
  createdAtMs: 'number',
};

const TEXT_SEGMENT: Record<string, FieldKind> = {
  liveBufferId: 'string',
  totalSegments: 'number',
  source: 'string',
  segmentIndex: 'number',
  utf16Length: 'number',
};

const TEXT_PARTIAL: Record<string, FieldKind> = {
  liveBufferId: 'string',
  source: 'string',
  utf16Length: 'number',
  revision: 'number',
};

const ROOT = path.resolve(__dirname, '..', '..');
const EVENT_NAMES =
  /"(?:pipelineLiveSegmentAppended|pipelineLiveTextSegmentAppended|pipelineLiveTextPartial)"/;
// A hand-written field of one of the three payloads (Kotlin `putString` / `putInt`, Objective-C
// dictionary literal or subscript).
const FIELD_LIST =
  /put(?:String|Int|Double)\("(?:segmentBufferId|segmentId|liveBufferId|totalSegments|segmentIndex|utf16Length|revision|durationUs|sourceAudioBufferId)"|@"(?:segmentBufferId|segmentId|totalSegments|utf16Length|revision|durationUs|sourceAudioBufferId)"\s*[:\]]/;

function sources(dir: string, ext: RegExp, out: string[] = []): string[] {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      if (!/node_modules|[\\/]build[\\/]|[\\/]\.cxx/.test(full)) {
        sources(full, ext, out);
      }
    } else if (ext.test(entry.name)) {
      out.push(full);
    }
  }
  return out;
}

describe('live event payloads are built once', () => {
  it('no platform source that emits one of the three events lists its fields', () => {
    const files = [
      ...sources(path.join(ROOT, 'android', 'src', 'main', 'java'), /\.kt$/),
      ...sources(path.join(ROOT, 'ios'), /\.(mm|m)$/),
    ];
    // The 25 lines in front of each emit of one of the events (where a body would be built).
    const offenders: string[] = [];
    for (const file of files) {
      const lines = fs.readFileSync(file, 'utf8').split('\n');
      lines.forEach((line, i) => {
        if (
          !EVENT_NAMES.test(line) &&
          !/@"pipelineLive(?:Segment|TextSegment|TextPartial)/.test(line)
        ) {
          return;
        }
        if (/supportedEvents|@\[/.test(line)) return;
        const window = lines.slice(Math.max(0, i - 25), i + 1).join('\n');
        if (FIELD_LIST.test(window))
          offenders.push(`${path.relative(ROOT, file)}:${i + 1}`);
      });
    }
    expect(offenders).toEqual([]);
  });
});

describe('live event payload wire', () => {
  const goldens = readGoldens();

  it('reads every fixture of the golden file', () => {
    expect([...goldens.keys()].sort()).toEqual([
      'segment_appended_annotated_confident',
      'segment_appended_manual_default',
      'text_partial_append_unicode_id',
      'text_partial_replace',
      'text_segment_appended',
    ]);
  });

  it('pipelineLiveSegmentAppended: the required keys, confidence only when present', () => {
    expect(goldens.get('segment_appended_manual_default')).toEqual(
      SEGMENT_REQUIRED
    );
    expect(goldens.get('segment_appended_annotated_confident')).toEqual({
      ...SEGMENT_REQUIRED,
      confidence: 'number',
    });
  });

  it('pipelineLiveTextSegmentAppended: the notification keys', () => {
    expect(goldens.get('text_segment_appended')).toEqual(TEXT_SEGMENT);
  });

  it('pipelineLiveTextPartial: the partial keys', () => {
    expect(goldens.get('text_partial_replace')).toEqual(TEXT_PARTIAL);
    expect(goldens.get('text_partial_append_unicode_id')).toEqual(TEXT_PARTIAL);
  });
});
