import { segmentFromJson, segmentToJson } from '../segment-serialization';
import type { TextSegment } from '../segment';

function makeSegment(): TextSegment {
  return {
    segmentId: 'one',
    domain: 'text',
    startOffset: 0,
    endOffset: 4,
    reason: 'manual_commit',
    source: 'external',
    createdAtMs: 0,
    segmentIndex: 0,
    text: 'test',
    textTruncated: false,
    utf16Length: 4,
    tokens: ['test'],
    timestampsUs: [0],
    emotion: 'neutral',
    event: 'speech',
    meta: { details: { from: 'test' } },
  };
}

it('rejects metadata that JSON would silently drop or replace', () => {
  const cycle: Record<string, unknown> = {};
  cycle.self = cycle;
  for (const value of [
    undefined,
    NaN,
    Infinity,
    -Infinity,
    cycle,
    new Map(),
    Symbol('s'),
  ]) {
    expect(() =>
      segmentToJson({ ...makeSegment(), meta: { items: [{ value }] } })
    ).toThrow(expect.objectContaining({ code: 'SEGMENT_INVALID' }));
  }
});

it('copies shared metadata independently and preserves JSON date semantics', () => {
  const shared = { values: [true, 0, null, new Date(NaN)] };
  const meta = segmentToJson({
    ...makeSegment(),
    meta: { a: shared, b: shared },
  }).meta;
  expect(meta?.a).toEqual({ values: [true, 0, null, null] });
  expect(meta?.a).not.toBe(meta?.b);
});

it('round-trips a text segment as detached JSON data', () => {
  const segment = makeSegment();
  const date = new Date(0);
  expect(segmentToJson({ ...segment, meta: { date } }).meta).toEqual({
    date: date.toISOString(),
  });
  expect(() => segmentToJson({ ...segment, meta: { id: BigInt(1) } })).toThrow(
    expect.objectContaining({
      code: 'SEGMENT_INVALID',
      message: expect.stringContaining('bigint'),
    })
  );

  const cause = new TypeError('unreadable metadata');
  const meta = {
    get value() {
      throw cause;
    },
  };
  expect(() => segmentToJson({ ...segment, meta })).toThrow(
    expect.objectContaining({ code: 'SEGMENT_INVALID', cause })
  );

  const json = segmentToJson(segment);
  expect(json).not.toBe(segment);
  expect(json.meta?.details).not.toBe(segment.meta?.details);
  expect(segmentFromJson(JSON.parse(JSON.stringify(json)))).toEqual(segment);
  expect(() => segmentToJson({ ...segment, utf16Length: 0 })).toThrow(
    expect.objectContaining({ code: 'SEGMENT_INVALID' })
  );
});
