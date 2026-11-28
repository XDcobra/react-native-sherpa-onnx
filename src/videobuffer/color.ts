import type { FileSource } from '../fileio/types';
import type {
  ExportVideoLayer,
  ExportVideoSegment,
  VideoColorCurve,
  VideoColorLook,
  VideoColorOverride,
  VideoDynamicRange,
  VideoLut,
  VideoProbeColor,
} from './types';
import { sdkError } from '../sdkError';
import { VideoBufferErrorCode } from './types';

/**
 * The colour of a composition, checked, and its native wire object
 * (`compose::ColourSpec`): `{ dynamicRange, hdrFormat, dolbyVision, luts,
 * pieces }` with one look per segment and the layers' looks. LUT files go as
 * FileSources the bridge resolves to paths; nothing is parsed here.
 */

const CURVES = ['sdr', 'hlg', 'pq', 'appleLog', 'log'] as const;
const INPUT_SPACES = ['rec709', 'appleLog', 'linear', 'source'] as const;
const PRIMARIES = [1, 5, 6, 9, 11, 12];

export type LookWire = {
  override?: { curve?: string; primaries?: number };
  lut?: { index: number; strength: number; inputSpace: string };
};

export type ColorWire = {
  dynamicRange?: VideoDynamicRange;
  hdrFormat?: 'hlg' | 'pq';
  dolbyVision?: 'drop' | 'regenerate';
  luts: FileSource[];
  pieces?: Array<LookWire | null>;
};

/** What `prepareComposition` puts into the wire: the colour object and each layer's look. */
export type PreparedColor = {
  wire: ColorWire;
  layers: Array<LookWire | null>;
};

function fail(at: string, what: string): never {
  throw sdkError(VideoBufferErrorCode.INVALID_ARGUMENT, `${at} ${what}`);
}

function isFileSource(v: unknown): v is FileSource {
  return (
    v !== null &&
    typeof v === 'object' &&
    typeof (v as { kind?: unknown }).kind === 'string'
  );
}

function checkOverride(o: unknown, at: string): VideoColorOverride {
  if (o === null || typeof o !== 'object') fail(at, 'must be an object');
  const v = o as VideoColorOverride;
  if (
    v.curve !== undefined &&
    !(CURVES as readonly string[]).includes(v.curve)
  ) {
    fail(`${at}.curve`, `must be one of ${CURVES.join(', ')}`);
  }
  if (v.primaries !== undefined && !PRIMARIES.includes(v.primaries)) {
    fail(
      `${at}.primaries`,
      `must be an H.273 primaries code (${PRIMARIES.join(', ')})`
    );
  }
  return v;
}

function checkLut(l: unknown, at: string): VideoLut {
  if (l === null || typeof l !== 'object') fail(at, 'must be an object');
  const v = l as VideoLut;
  if (!isFileSource(v.source)) fail(`${at}.source`, 'must be a FileSource');
  if (
    v.strength !== undefined &&
    !(
      typeof v.strength === 'number' &&
      Number.isFinite(v.strength) &&
      v.strength >= 0 &&
      v.strength <= 1
    )
  ) {
    fail(`${at}.strength`, 'must be 0..1');
  }
  if (
    v.inputSpace !== undefined &&
    !(INPUT_SPACES as readonly string[]).includes(v.inputSpace)
  ) {
    fail(`${at}.inputSpace`, `must be one of ${INPUT_SPACES.join(', ')}`);
  }
  return v;
}

/** The colour options of `exportVideo` (or a still / thumbnails / the preview). */
export type ColorOptions = VideoColorLook & {
  dynamicRange?: VideoDynamicRange;
  hdrFormat?: 'hlg' | 'pq';
  dolbyVision?: 'drop' | 'regenerate';
};

/**
 * Checks the options' and the segments' / layers' colour and builds the wire.
 * Segments without their own look take the options' look (blanks and stills
 * none); without segments the one range takes it. `undefined`: no colour
 * options at all (today's export; HDR clips are still tone mapped natively).
 */
export function prepareColor(
  options: ColorOptions | undefined,
  segments: ExportVideoSegment[] | undefined,
  layers: ExportVideoLayer[] | undefined
): PreparedColor | undefined {
  const o = options ?? {};
  if (
    o.dynamicRange !== undefined &&
    o.dynamicRange !== 'sdr' &&
    o.dynamicRange !== 'keepHdr'
  ) {
    fail('dynamicRange', "must be 'sdr' or 'keepHdr'");
  }
  if (
    o.hdrFormat !== undefined &&
    o.hdrFormat !== 'hlg' &&
    o.hdrFormat !== 'pq'
  ) {
    fail('hdrFormat', "must be 'hlg' or 'pq'");
  }
  if (
    o.dolbyVision !== undefined &&
    o.dolbyVision !== 'drop' &&
    o.dolbyVision !== 'regenerate'
  ) {
    fail('dolbyVision', "must be 'drop' or 'regenerate'");
  }
  if (o.dolbyVision === 'regenerate' && o.dynamicRange !== 'keepHdr') {
    fail('dolbyVision', "'regenerate' needs dynamicRange 'keepHdr'");
  }
  if (o.dolbyVision === 'regenerate' && o.hdrFormat === 'pq') {
    fail(
      'dolbyVision',
      "'regenerate' writes Dolby Vision 8.4 (HLG): not with hdrFormat 'pq'"
    );
  }
  const luts: FileSource[] = [];
  const lutIndex = new Map<string, number>();
  const look = (
    override: unknown,
    lut: unknown,
    at: string
  ): LookWire | null => {
    const w: LookWire = {};
    if (override !== undefined) {
      const ov = checkOverride(override, `${at}.colorOverride`);
      w.override = {};
      if (ov.curve !== undefined) w.override.curve = ov.curve;
      if (ov.primaries !== undefined) w.override.primaries = ov.primaries;
    }
    if (lut !== undefined && lut !== null) {
      const l = checkLut(lut, `${at}.lut`);
      const key = JSON.stringify(l.source);
      let index = lutIndex.get(key);
      if (index === undefined) {
        index = luts.length;
        luts.push(l.source);
        lutIndex.set(key, index);
      }
      w.lut = {
        index,
        strength: l.strength ?? 1,
        inputSpace: l.inputSpace ?? 'rec709',
      };
    }
    return w.override || w.lut ? w : null;
  };
  const defaultLook = (at: string) => look(o.colorOverride, o.lut, at);
  let pieces: Array<LookWire | null> | undefined;
  if (segments && segments.length > 0) {
    pieces = segments.map((s, i) => {
      const seg = s as {
        blankUs?: number;
        durationUs?: number;
        colorOverride?: unknown;
        lut?: unknown;
      };
      if (seg.blankUs !== undefined || seg.durationUs !== undefined)
        return null;
      const own = seg.colorOverride !== undefined || seg.lut !== undefined;
      return own
        ? look(
            seg.colorOverride ?? o.colorOverride,
            seg.lut === undefined ? o.lut : seg.lut,
            `segments[${i}]`
          )
        : defaultLook(`segments[${i}]`);
    });
  } else if (o.colorOverride !== undefined || o.lut !== undefined) {
    pieces = [defaultLook('options')];
  }
  if (pieces && pieces.every((p) => p === null)) pieces = undefined;
  const layerLooks = (layers ?? []).map((l, i) =>
    look(l.colorOverride, l.lut, `layers[${i}]`)
  );
  const anyLayer = layerLooks.some((l) => l !== null);
  if (
    o.dynamicRange === undefined &&
    o.hdrFormat === undefined &&
    o.dolbyVision === undefined &&
    pieces === undefined &&
    !anyLayer
  ) {
    return undefined;
  }
  const wire: ColorWire = { luts };
  if (o.dynamicRange !== undefined) wire.dynamicRange = o.dynamicRange;
  if (o.hdrFormat !== undefined) wire.hdrFormat = o.hdrFormat;
  if (o.dolbyVision !== undefined) wire.dolbyVision = o.dolbyVision;
  if (pieces) wire.pieces = pieces;
  return { wire, layers: layerLooks };
}

const PROBE_CURVES: readonly VideoColorCurve[] = [
  'sdr',
  'hlg',
  'pq',
  'appleLog',
  'log',
  'unknown',
];

/** The probe's colour: H.273 codes plus the native extras (`colorJson`). */
export function parseProbeColor(
  color: Record<string, unknown>,
  extrasJson: unknown
): VideoProbeColor {
  let x: Record<string, unknown> = {};
  if (typeof extrasJson === 'string' && extrasJson.length > 0) {
    try {
      x = JSON.parse(extrasJson) as Record<string, unknown>;
    } catch {
      x = {};
    }
  }
  const transfer = Number(color.transfer ?? 2);
  // Without the native extras (an older bridge), the curve the H.273 code names.
  const fromTransfer: VideoColorCurve =
    transfer === 16
      ? 'pq'
      : transfer === 18
      ? 'hlg'
      : [1, 2, 6, 7, 13, 14, 15].includes(transfer)
      ? 'sdr'
      : 'unknown';
  const curve = PROBE_CURVES.includes(x.curve as VideoColorCurve)
    ? (x.curve as VideoColorCurve)
    : fromTransfer;
  const out: VideoProbeColor = {
    primaries: Number(color.primaries ?? 2),
    transfer: Number(color.transfer ?? 2),
    matrix: Number(color.matrix ?? 2),
    range: Number(color.range ?? 0),
    curve,
    bitDepth: typeof x.bitDepth === 'number' ? x.bitDepth : 8,
  };
  if (x.dolbyVision && typeof x.dolbyVision === 'object') {
    out.dolbyVision = x.dolbyVision as VideoProbeColor['dolbyVision'];
  }
  if (x.masteringDisplay && typeof x.masteringDisplay === 'object') {
    out.masteringDisplay =
      x.masteringDisplay as VideoProbeColor['masteringDisplay'];
  }
  if (x.contentLight && typeof x.contentLight === 'object') {
    out.contentLight = x.contentLight as VideoProbeColor['contentLight'];
  }
  return out;
}
