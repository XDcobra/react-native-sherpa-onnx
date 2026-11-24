import type {
  ExportVideoCanvas,
  ExportVideoCrop,
  ExportVideoFit,
  ExportVideoSegment,
} from './types';

function isFiniteNumber(v: unknown): v is number {
  return typeof v === 'number' && Number.isFinite(v);
}

export function normalizeFit(
  fit: ExportVideoFit | undefined,
  at: string
): ExportVideoFit | undefined {
  if (fit === undefined) return undefined;
  if (fit !== 'fill' && fit !== 'fit') {
    throw new Error(`VIDEO_INVALID_ARGUMENT: ${at} must be 'fill' or 'fit'`);
  }
  return fit;
}

export function normalizeCrop(
  crop: ExportVideoCrop | undefined,
  at: string
): ExportVideoCrop | undefined {
  if (crop === undefined) return undefined;
  if (crop === null || typeof crop !== 'object') {
    throw new Error(`VIDEO_INVALID_ARGUMENT: ${at} must be an object`);
  }
  const x = crop.x ?? 0.5;
  const y = crop.y ?? 0.5;
  if (
    !isFiniteNumber(x) ||
    x < 0 ||
    x > 1 ||
    !isFiniteNumber(y) ||
    y < 0 ||
    y > 1
  ) {
    throw new Error(`VIDEO_INVALID_ARGUMENT: ${at}.x and .y must be 0..1`);
  }
  if (!isFiniteNumber(crop.zoom) || crop.zoom < 1 || crop.zoom > 32) {
    throw new Error(`VIDEO_INVALID_ARGUMENT: ${at}.zoom must be 1..32`);
  }
  return { x, y, zoom: crop.zoom };
}

/** `'#rgb'` / `'#rrggbb'` as sRGB 0..1. */
function parseHexColour(value: unknown, at: string): [number, number, number] {
  const m =
    typeof value === 'string'
      ? /^#([0-9a-fA-F]{3}|[0-9a-fA-F]{6})$/.exec(value)
      : null;
  if (!m) {
    throw new Error(
      `VIDEO_INVALID_ARGUMENT: ${at} must be '#rgb' or '#rrggbb'`
    );
  }
  let hex = m[1] as string;
  if (hex.length === 3) {
    hex = hex
      .split('')
      .map((c) => c + c)
      .join('');
  }
  return [
    parseInt(hex.slice(0, 2), 16) / 255,
    parseInt(hex.slice(2, 4), 16) / 255,
    parseInt(hex.slice(4, 6), 16) / 255,
  ];
}

/**
 * Native wire format of the canvas and the framing (E23), or `undefined` when
 * the options ask for none (the export is then exactly what it was before):
 * `[width, height, background (0 colour, 1 blur), r, g, b, blurRadius]`, then
 * per segment (one without `segments`) `[fit (0 unset, 1 fill, 2 fit), x, y,
 * zoom, hasCrop]`. Blank segments take zeros.
 */
export function buildFraming(
  options:
    | {
        canvas?: ExportVideoCanvas;
        fit?: ExportVideoFit;
        crop?: ExportVideoCrop;
      }
    | undefined,
  segments: ExportVideoSegment[] | undefined
): number[] | undefined {
  const canvas = options?.canvas;
  const fit = normalizeFit(options?.fit, 'fit');
  const crop = normalizeCrop(options?.crop, 'crop');
  const anySegment = (segments ?? []).some(
    (s) =>
      s.blankUs === undefined && (s.fit !== undefined || s.crop !== undefined)
  );
  if (
    canvas === undefined &&
    fit === undefined &&
    crop === undefined &&
    !anySegment
  ) {
    return undefined;
  }
  let width = 0;
  let height = 0;
  let bg = 0;
  let rgb: [number, number, number] = [0, 0, 0];
  let radius = 0;
  if (canvas !== undefined) {
    if (canvas === null || typeof canvas !== 'object') {
      throw new Error('VIDEO_INVALID_ARGUMENT: canvas must be an object');
    }
    for (const [name, v] of [
      ['width', canvas.width],
      ['height', canvas.height],
    ] as const) {
      if (!isFiniteNumber(v) || v < 1 || v > 16384) {
        throw new Error(
          `VIDEO_INVALID_ARGUMENT: canvas.${name} must be a number 1..16384`
        );
      }
    }
    width = Math.trunc(canvas.width);
    height = Math.trunc(canvas.height);
    const background = canvas.background;
    if (background !== undefined) {
      if (background === null || typeof background !== 'object') {
        throw new Error(
          'VIDEO_INVALID_ARGUMENT: canvas.background must be an object'
        );
      }
      if (background.blur !== undefined) {
        if (background.color !== undefined) {
          throw new Error(
            'VIDEO_INVALID_ARGUMENT: canvas.background is either { blur } or { color }'
          );
        }
        const r = background.blur?.radius;
        if (!isFiniteNumber(r) || r < 0 || r > 256) {
          throw new Error(
            'VIDEO_INVALID_ARGUMENT: canvas.background.blur.radius must be 0..256'
          );
        }
        bg = 1;
        radius = r;
      } else if (background.color !== undefined) {
        rgb = parseHexColour(background.color, 'canvas.background.color');
      } else {
        throw new Error(
          'VIDEO_INVALID_ARGUMENT: canvas.background is either { blur } or { color }'
        );
      }
    }
  }
  const out = [width, height, bg, rgb[0], rgb[1], rgb[2], radius];
  const pieces = segments ?? [undefined];
  for (const seg of pieces) {
    if (seg !== undefined && seg.blankUs !== undefined) {
      out.push(0, 0, 0, 0, 0);
      continue;
    }
    const f = seg?.fit ?? fit;
    const c = seg?.crop ?? crop;
    out.push(
      f === undefined ? 0 : f === 'fill' ? 1 : 2,
      c?.x ?? 0.5,
      c?.y ?? 0.5,
      c?.zoom ?? 1,
      c ? 1 : 0
    );
  }
  return out;
}
