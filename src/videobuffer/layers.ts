import { assertFileSourceSupportedOnPlatform } from '../fileio/platformValidation';
import type { FileSource } from '../fileio/types';
import type { ColorWire, PreparedColor } from './color';
import { parseColorString } from './colorString';
import type {
  ExportVideoImageSource,
  ExportVideoLayer,
  ExportVideoSegment,
  ExportVideoVideoSource,
} from './types';
import { sdkError } from '../sdkError';

/**
 * E24 / E15 / E16: the sources and layers of a composition, checked, and the
 * native wire object `{ sources, pieces, layers }` (`compose::CompositionSpec`).
 * Videos given as files are opened as offline VideoBuffers for the call (the
 * preview keeps them for its lifetime); images go as FileSources the bridge
 * resolves to paths. Nothing is decoded here.
 */

function isFiniteNumber(v: unknown): v is number {
  return typeof v === 'number' && Number.isFinite(v);
}

function isFraction(v: unknown): v is number {
  return isFiniteNumber(v) && v >= 0 && v <= 1;
}

function fail(at: string, what: string): never {
  throw sdkError('VIDEO_INVALID_ARGUMENT', `${at} ${what}`);
}

function isBufferSource(v: unknown): boolean {
  if (typeof v === 'string') return true;
  if (v === null || typeof v !== 'object') return false;
  return 'bufferId' in v || 'info' in v;
}

function isFileSource(v: unknown): v is FileSource {
  return (
    v !== null &&
    typeof v === 'object' &&
    typeof (v as { kind?: unknown }).kind === 'string'
  );
}

/** @internal checks a source; returns it unchanged. */
export function normalizeCompositionSource(
  source: unknown,
  at: string,
  allow: 'video' | 'image' | 'either'
): ExportVideoVideoSource | ExportVideoImageSource {
  if (source === null || typeof source !== 'object') {
    fail(at, 'must be { video } or { image }');
  }
  const s = source as { video?: unknown; image?: unknown };
  const hasVideo = s.video !== undefined;
  const hasImage = s.image !== undefined;
  if (hasVideo === hasImage) fail(at, 'must be { video } or { image }');
  if (hasVideo) {
    if (allow === 'image') fail(at, 'must be { image } here');
    if (isFileSource(s.video)) {
      assertFileSourceSupportedOnPlatform(s.video);
    } else if (!isBufferSource(s.video)) {
      fail(at + '.video', 'must be a FileSource or an offline VideoBuffer');
    }
    return { video: s.video as ExportVideoVideoSource['video'] };
  }
  if (allow === 'video') fail(at, 'must be { video } here');
  if (!isFileSource(s.image)) fail(at + '.image', 'must be a FileSource');
  assertFileSourceSupportedOnPlatform(s.image);
  return { image: s.image };
}

/**
 * Validates `layers`; returns them with integer µs and defaults filled in.
 * @internal shared with the preview (`videopreview`).
 */
export function normalizeExportLayers(
  layers: ExportVideoLayer[] | undefined
): ExportVideoLayer[] | undefined {
  if (layers === undefined) return undefined;
  if (!Array.isArray(layers)) {
    throw sdkError('VIDEO_INVALID_ARGUMENT', 'layers must be an array');
  }
  return layers.map((l, i) => {
    const at = `layers[${i}]`;
    if (l === null || typeof l !== 'object') fail(at, 'must be an object');
    const source = normalizeCompositionSource(
      l.source,
      `${at}.source`,
      'either'
    );
    if (
      !isFiniteNumber(l.fromUs) ||
      !isFiniteNumber(l.toUs) ||
      l.fromUs < 0 ||
      l.toUs <= l.fromUs
    ) {
      fail(at, 'needs finite 0 <= fromUs < toUs');
    }
    const sourceInUs = l.sourceInUs ?? 0;
    if (!isFiniteNumber(sourceInUs) || sourceInUs < 0) {
      fail(`${at}.sourceInUs`, 'must be a finite number >= 0');
    }
    const b = l.box;
    if (b === null || typeof b !== 'object') fail(`${at}.box`, 'is required');
    if (!isFiniteNumber(b.cx) || !isFiniteNumber(b.cy)) {
      fail(`${at}.box`, 'cx and cy must be finite numbers');
    }
    if (!isFiniteNumber(b.w) || b.w <= 0 || b.w > 4) {
      fail(`${at}.box.w`, 'must be > 0 and <= 4');
    }
    const rotation = b.rotation ?? 0;
    if (!isFiniteNumber(rotation)) fail(`${at}.box.rotation`, 'must be finite');
    let sourceRect = l.sourceRect;
    if (sourceRect !== undefined) {
      const r = sourceRect;
      if (
        r === null ||
        typeof r !== 'object' ||
        !isFraction(r.x) ||
        !isFraction(r.y) ||
        !isFraction(r.w) ||
        !isFraction(r.h) ||
        r.w === 0 ||
        r.h === 0 ||
        r.x + r.w > 1 + 1e-9 ||
        r.y + r.h > 1 + 1e-9
      ) {
        fail(
          `${at}.sourceRect`,
          'must be { x, y, w, h }: fractions of the picture, inside it'
        );
      }
      sourceRect = { x: r.x, y: r.y, w: r.w, h: r.h };
    }
    const shape = l.shape ?? 'rect';
    if (shape !== 'rect' && shape !== 'round' && shape !== 'circle') {
      fail(`${at}.shape`, "must be 'rect', 'round' or 'circle'");
    }
    const cornerRadius = l.cornerRadius ?? 0;
    if (
      !isFiniteNumber(cornerRadius) ||
      cornerRadius < 0 ||
      cornerRadius > 0.5
    ) {
      fail(`${at}.cornerRadius`, 'must be 0..0.5 (of the box’s shorter side)');
    }
    let border = l.border;
    if (border !== undefined) {
      if (
        border === null ||
        typeof border !== 'object' ||
        !isFiniteNumber(border.width) ||
        border.width < 0 ||
        border.width > 0.5
      ) {
        fail(
          `${at}.border.width`,
          'must be 0..0.5 (of the frame’s shorter side)'
        );
      }
      parseColorString(border.color, `${at}.border.color`, {
        alpha: true,
        code: 'VIDEO_INVALID_ARGUMENT',
      });
      border = { width: border.width, color: border.color };
    }
    const opacity = l.opacity ?? 1;
    if (!isFraction(opacity)) fail(`${at}.opacity`, 'must be 0..1');
    const z = l.z ?? 0;
    if (!Number.isInteger(z)) fail(`${at}.z`, 'must be an integer');
    const volume = l.volume ?? 1;
    if (!isFiniteNumber(volume) || volume < 0 || volume > 4) {
      fail(`${at}.volume`, 'must be 0..4');
    }
    const out: ExportVideoLayer = {
      source,
      fromUs: Math.trunc(l.fromUs),
      toUs: Math.trunc(l.toUs),
      sourceInUs: Math.trunc(sourceInUs),
      box: { cx: b.cx, cy: b.cy, w: b.w, rotation },
      shape,
      cornerRadius,
      opacity,
      z,
      volume,
    };
    if (sourceRect) out.sourceRect = sourceRect;
    if (border) out.border = border;
    // E25: checked by `prepareColor`.
    if (l.colorOverride !== undefined) out.colorOverride = l.colorOverride;
    if (l.lut !== undefined) out.lut = l.lut;
    return out;
  });
}

/** The native wire object of a composition's sources and layers. */
export type CompositionWire = {
  sources: Array<{ video: string } | { image: FileSource }>;
  pieces?: number[];
  layers?: Array<Record<string, unknown>>;
  /** E25 (`color.ts`). */
  color?: ColorWire;
};

/** A composition's wire object and the VideoBuffers opened for it. */
export type PreparedComposition = {
  /** Undefined: the clip alone (no further sources, no layers). */
  wire: CompositionWire | undefined;
  /** The VideoBuffers opened for file sources; released by `release`. */
  opened: string[];
  release: () => Promise<void>;
};

export type CompositionOpeners = {
  /** Opens a video file as an offline VideoBuffer; returns its id. */
  openVideo: (source: FileSource) => Promise<string>;
  /** The id of a VideoBuffer the app passed. */
  bufferId: (source: unknown) => string;
  release: (id: string) => Promise<void>;
};

function sourceKey(source: ExportVideoVideoSource['video']): string {
  return isFileSource(source) ? JSON.stringify(source) : '';
}

/**
 * Builds the wire object: segments' videos share one source per file (they
 * follow each other), every layer gets a source of its own (a layer decodes
 * while the segments do), images are shared. A layer may not show the
 * exported clip's own VideoBuffer (open the file again instead).
 * @internal shared with the preview.
 */
export async function prepareComposition(
  mainId: string,
  segments: ExportVideoSegment[] | undefined,
  layers: ExportVideoLayer[] | undefined,
  openers: CompositionOpeners,
  color?: PreparedColor
): Promise<PreparedComposition> {
  const anySource = (segments ?? []).some((s) => s.source !== undefined);
  const anyLayer = (layers ?? []).length > 0;
  const opened: string[] = [];
  const release = async () => {
    const ids = opened.splice(0, opened.length);
    for (const id of ids) {
      await openers.release(id).catch(() => undefined);
    }
  };
  if (!anySource && !anyLayer) {
    return {
      wire: color ? { sources: [], color: color.wire } : undefined,
      opened,
      release,
    };
  }
  const sources: CompositionWire['sources'] = [];
  const imageIndex = new Map<string, number>();
  const segmentVideoIndex = new Map<string, number>();
  const bufferIndex = new Map<string, number>();
  try {
    const addImage = (image: FileSource): number => {
      const key = JSON.stringify(image);
      const known = imageIndex.get(key);
      if (known !== undefined) return known;
      sources.push({ image });
      imageIndex.set(key, sources.length);
      return sources.length;
    };
    const addVideo = async (
      video: ExportVideoVideoSource['video'],
      shareFiles: boolean,
      at: string
    ): Promise<number> => {
      if (!isFileSource(video)) {
        const id = openers.bufferId(video);
        if (id === mainId) {
          if (shareFiles) return 0;
          fail(
            at,
            'cannot be the exported clip’s own VideoBuffer while it plays (give the file as a FileSource)'
          );
        }
        const known = bufferIndex.get(id);
        if (known !== undefined) return known;
        sources.push({ video: id });
        bufferIndex.set(id, sources.length);
        return sources.length;
      }
      const key = sourceKey(video);
      if (shareFiles) {
        const known = segmentVideoIndex.get(key);
        if (known !== undefined) return known;
      }
      const id = await openers.openVideo(video);
      opened.push(id);
      sources.push({ video: id });
      if (shareFiles) segmentVideoIndex.set(key, sources.length);
      return sources.length;
    };
    const pieces: number[] = [];
    for (let i = 0; i < (segments ?? []).length; i += 1) {
      const seg = segments![i]!;
      if (seg.source === undefined) {
        pieces.push(0);
      } else if (seg.source.image !== undefined) {
        pieces.push(addImage(seg.source.image));
      } else {
        pieces.push(
          await addVideo(seg.source.video!, true, `segments[${i}].source.video`)
        );
      }
    }
    const wireLayers: Array<Record<string, unknown>> = [];
    for (let i = 0; i < (layers ?? []).length; i += 1) {
      const l = layers![i]!;
      const k =
        l.source.image !== undefined
          ? addImage(l.source.image)
          : await addVideo(l.source.video!, false, `layers[${i}].source.video`);
      const w: Record<string, unknown> = {
        source: k,
        fromUs: l.fromUs,
        toUs: l.toUs,
        sourceInUs: l.sourceInUs ?? 0,
        cx: l.box.cx,
        cy: l.box.cy,
        w: l.box.w,
        rotation: l.box.rotation ?? 0,
        shape: l.shape ?? 'rect',
        cornerRadius: l.cornerRadius ?? 0,
        opacity: l.opacity ?? 1,
        z: l.z ?? 0,
        volume: l.volume ?? 1,
      };
      if (l.sourceRect) {
        const r = l.sourceRect;
        w.sourceRect = [r.x, r.y, r.w, r.h];
      }
      if (l.border) w.border = { width: l.border.width, color: l.border.color };
      const look = color?.layers[i];
      if (look) w.color = look;
      wireLayers.push(w);
    }
    const wire: CompositionWire = { sources };
    if (anySource) wire.pieces = pieces;
    if (wireLayers.length > 0) wire.layers = wireLayers;
    if (color) wire.color = color.wire;
    return { wire, opened, release };
  } catch (e) {
    await release();
    throw e;
  }
}
