import { sdkError } from '../sdkError';

/**
 * The one colour grammar of the SDK: `#rgb`, `#rgba`, `#rrggbb` or
 * `#rrggbbaa` (hex digits in either case, the `#` required), straight sRGB.
 * Colours that cross the bridge as strings (texts, layer borders) are parsed
 * natively by `compose::ParseColorString`; this reads the same grammar for
 * the ones JS sends as numbers (canvas background, peaks images) and checks
 * the others early. Both are tested on `test/fixtures/color/color_strings.json`.
 */
export const COLOR_STRING_GRAMMAR = "'#rgb', '#rgba', '#rrggbb' or '#rrggbbaa'";

const COLOR = /^#([0-9a-fA-F]{3,4}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/;

/**
 * Parses `value` as RGBA 0..1. `alpha: false` is a field whose colour is
 * opaque by nature (a solid canvas, an RGB image): an alpha digit is an error.
 * Throws `code` naming `at`.
 * @internal
 */
export function parseColorString(
  value: unknown,
  at: string,
  options: { alpha: boolean; code: string }
): [number, number, number, number] {
  const m = typeof value === 'string' ? COLOR.exec(value) : null;
  if (!m) {
    throw sdkError(options.code, `${at} must be ${COLOR_STRING_GRAMMAR}`);
  }
  const hex = m[1]!;
  const short = hex.length <= 4;
  const digits = short ? hex.split('').map((c) => c + c) : hex.match(/../g)!;
  if (digits.length === 4 && !options.alpha) {
    throw sdkError(options.code, `${at} has no alpha: use '#rgb' or '#rrggbb'`);
  }
  const ch = digits.map((d) => parseInt(d, 16) / 255);
  return [ch[0]!, ch[1]!, ch[2]!, ch[3] ?? 1];
}
