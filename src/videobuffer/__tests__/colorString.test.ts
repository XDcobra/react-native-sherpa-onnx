import table from '../../../test/fixtures/color/color_strings.json';
import { parseColorString } from '../colorString';

/**
 * The one colour grammar (X-15). The host tests read the same table
 * (test/cpp/compose/compose_color_string_test.cpp), so the JS and the native
 * parser accept and reject the same strings.
 */
describe('parseColorString', () => {
  const code = 'VIDEO_INVALID_ARGUMENT';

  it.each(table.valid.map((v) => [v.s, v] as const))('reads %s', (_s, v) => {
    const got = parseColorString(v.s, 'c', { alpha: true, code });
    got.forEach((c, k) => expect(c * 255).toBeCloseTo(v.rgba[k]!, 9));
  });

  it.each(table.invalid.map((s) => [s] as const))(
    'rejects "%s" with a code',
    (s) => {
      expect(() =>
        parseColorString(s, 'x.color', { alpha: true, code })
      ).toThrow(
        expect.objectContaining({
          code,
          message:
            "VIDEO_INVALID_ARGUMENT: x.color must be '#rgb', '#rgba', '#rrggbb' or '#rrggbbaa'",
        })
      );
    }
  );

  it('rejects an alpha digit where the field is opaque, and only there', () => {
    for (const v of table.valid) {
      const call = () =>
        parseColorString(v.s, 'canvas.background.color', {
          alpha: false,
          code,
        });
      if (v.alpha) {
        expect(call).toThrow(/canvas.background.color has no alpha/);
      } else {
        expect(call).not.toThrow();
      }
    }
  });

  it('rejects what is not a string', () => {
    for (const v of [undefined, null, 0xffffff, ['#fff'], { r: 1 }]) {
      expect(() => parseColorString(v, 'c', { alpha: true, code })).toThrow(
        expect.objectContaining({ code })
      );
    }
  });
});
