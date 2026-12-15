import { segmentFromJson, segmentToJson } from '../segment-serialization';
import type { TextSegment } from '../segment';

it('round-trips a text segment as detached JSON data', () => {
  const segment: TextSegment = {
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

  const date = new Date(0);
  expect(segmentToJson({ ...segment, meta: { date } }).meta).toEqual({
    date: date.toISOString(),
  });
  expect(() => segmentToJson({ ...segment, meta: { id: BigInt(1) } })).toThrow(
    expect.objectContaining({
      code: 'SEGMENT_INVALID',
      cause: expect.any(TypeError),
    })
  );

  const json = segmentToJson(segment);
  expect(json).not.toBe(segment);
  expect(json.meta?.details).not.toBe(segment.meta?.details);
  expect(segmentFromJson(JSON.parse(JSON.stringify(json)))).toEqual(segment);
  expect(() => segmentToJson({ ...segment, utf16Length: 0 })).toThrow(
    expect.objectContaining({ code: 'SEGMENT_INVALID' })
  );
});
