import { assertFileSourceSupportedOnPlatform } from '../fileio/platformValidation';
import type { FileSource } from '../fileio/types';
import { sdkError } from '../sdkError';
import { VideoBufferErrorCode } from './types';
import type { PreparedColor } from './color';
import { normalizeCrop, normalizeFit } from './framing';
import {
  normalizeCompositionSource,
  prepareComposition,
  type PreparedComposition,
} from './layers';
import { resolveOfflineVideoBufferId } from './ids';
import type {
  ExportVideoClipSegment,
  ExportVideoOptions,
  ExportVideoOverlay,
  ExportVideoSegment,
  OfflineVideoBufferIdSource,
} from './types';
// Called only at run time, so the import cycle with the module entry is safe.
import {
  createOfflineVideoBufferFromFile,
  releasePipelineVideoBuffer,
} from './index';

export function isFiniteNumber(v: unknown): v is number {
  return typeof v === 'number' && Number.isFinite(v);
}

/**
 * Validates `segments`; returns them with integer µs, or `undefined` when absent.
 * Shared with the preview (`videopreview`), which takes the same description.
 */
export function normalizeExportSegments(
  segments: ExportVideoSegment[] | undefined
): ExportVideoSegment[] | undefined {
  if (segments === undefined) {
    return undefined;
  }
  if (!Array.isArray(segments) || segments.length === 0) {
    throw sdkError(
      VideoBufferErrorCode.INVALID_ARGUMENT,
      'segments must be a non-empty array'
    );
  }
  return segments.map((seg, i): ExportVideoSegment => {
    if (seg === null || typeof seg !== 'object') {
      throw sdkError(
        VideoBufferErrorCode.INVALID_ARGUMENT,
        `segments[${i}] must be an object`
      );
    }
    if (seg.durationUs !== undefined) {
      // A still image for `durationUs`.
      if (
        seg.fromUs !== undefined ||
        seg.toUs !== undefined ||
        seg.blankUs !== undefined
      ) {
        throw sdkError(
          VideoBufferErrorCode.INVALID_ARGUMENT,
          `segments[${i}] is either { durationUs, source: { image } }, { blankUs } or { fromUs, toUs }`
        );
      }
      const durationUs = isFiniteNumber(seg.durationUs)
        ? Math.trunc(seg.durationUs)
        : 0;
      if (durationUs <= 0) {
        throw sdkError(
          VideoBufferErrorCode.INVALID_ARGUMENT,
          `segments[${i}].durationUs must be a finite number >= 1`
        );
      }
      const source = normalizeCompositionSource(
        seg.source,
        `segments[${i}].source`,
        'image'
      ) as { image: FileSource };
      const still: ExportVideoSegment = { durationUs, source };
      const fit = normalizeFit(seg.fit, `segments[${i}].fit`);
      if (fit !== undefined) still.fit = fit;
      const crop = normalizeCrop(seg.crop, `segments[${i}].crop`);
      if (crop !== undefined) still.crop = crop;
      return still;
    }
    if (seg.blankUs !== undefined) {
      if (seg.fromUs !== undefined || seg.toUs !== undefined) {
        throw sdkError(
          VideoBufferErrorCode.INVALID_ARGUMENT,
          `segments[${i}] is either { blankUs } or { fromUs, toUs }`
        );
      }
      if (seg.fit !== undefined || seg.crop !== undefined) {
        throw sdkError(
          VideoBufferErrorCode.INVALID_ARGUMENT,
          `segments[${i}] is a blank: it takes no fit or crop`
        );
      }
      const blankUs = isFiniteNumber(seg.blankUs) ? Math.trunc(seg.blankUs) : 0;
      if (blankUs <= 0) {
        throw sdkError(
          VideoBufferErrorCode.INVALID_ARGUMENT,
          `segments[${i}].blankUs must be a finite number >= 1`
        );
      }
      return { blankUs };
    }
    if (
      !isFiniteNumber(seg.fromUs) ||
      !isFiniteNumber(seg.toUs) ||
      seg.fromUs < 0 ||
      seg.toUs <= seg.fromUs
    ) {
      throw sdkError(
        VideoBufferErrorCode.INVALID_ARGUMENT,
        `segments[${i}] needs finite 0 <= fromUs < toUs`
      );
    }
    const clip: ExportVideoClipSegment = {
      fromUs: Math.trunc(seg.fromUs),
      toUs: Math.trunc(seg.toUs),
    };
    if (seg.source !== undefined) {
      // A range of another video.
      clip.source = normalizeCompositionSource(
        seg.source,
        `segments[${i}].source`,
        'video'
      ) as ExportVideoClipSegment['source'];
    }
    const fit = normalizeFit(seg.fit, `segments[${i}].fit`);
    if (fit !== undefined) clip.fit = fit;
    const crop = normalizeCrop(seg.crop, `segments[${i}].crop`);
    if (crop !== undefined) clip.crop = crop;
    // Checked by `prepareColor`.
    if (seg.colorOverride !== undefined) clip.colorOverride = seg.colorOverride;
    if (seg.lut !== undefined) clip.lut = seg.lut;
    return clip;
  });
}

/**
 * Native wire format: `[fromUs, toUs, blankUs]` per segment (`blankUs` 0 = clip
 * range; a still is timed like a blank, its image comes with the composition's
 * `pieces`).
 * Shared with the preview (`videopreview`).
 */
export function flattenExportSegments(
  segments: ExportVideoSegment[]
): number[] {
  return segments.flatMap((seg) =>
    seg.blankUs !== undefined
      ? [0, 0, seg.blankUs]
      : seg.durationUs !== undefined
      ? [0, 0, seg.durationUs]
      : [seg.fromUs, seg.toUs, 0]
  );
}

/**
 * Opens the composition's video files as VideoBuffers for the call and
 * builds its native wire object (`undefined`: the clip alone).
 * Shared with the preview (`videopreview`).
 */
export function prepareExportComposition(
  mainId: string,
  segments: ExportVideoSegment[] | undefined,
  layers: ExportVideoOptions['layers'],
  color?: PreparedColor
): Promise<PreparedComposition> {
  return prepareComposition(
    mainId,
    segments,
    layers,
    {
      openVideo: async (source) =>
        (await createOfflineVideoBufferFromFile(source)).bufferId,
      bufferId: (source) =>
        resolveOfflineVideoBufferId(source as OfflineVideoBufferIdSource),
      release: (id) => releasePipelineVideoBuffer(id),
    },
    color
  );
}

function isFraction(v: unknown): v is number {
  return isFiniteNumber(v) && v >= 0 && v <= 1;
}

/** Shared with the preview (`videopreview`). */
export function normalizeExportOverlays(
  overlays: ExportVideoOverlay[] | undefined
): ExportVideoOverlay[] | undefined {
  if (overlays === undefined) {
    return undefined;
  }
  if (!Array.isArray(overlays)) {
    throw sdkError(
      VideoBufferErrorCode.INVALID_ARGUMENT,
      'overlays must be an array'
    );
  }
  return overlays.map((o, i) => {
    const at = `overlays[${i}]`;
    if (o?.image == null || typeof o.image !== 'object') {
      throw sdkError(
        VideoBufferErrorCode.INVALID_ARGUMENT,
        `${at}.image must be a FileSource`
      );
    }
    assertFileSourceSupportedOnPlatform(o.image);
    if (
      !isFiniteNumber(o.fromUs) ||
      !isFiniteNumber(o.toUs) ||
      o.fromUs < 0 ||
      o.toUs <= o.fromUs
    ) {
      throw sdkError(
        VideoBufferErrorCode.INVALID_ARGUMENT,
        `${at} needs finite 0 <= fromUs < toUs`
      );
    }
    if (
      !isFraction(o.x) ||
      !isFraction(o.y) ||
      !isFraction(o.w) ||
      !isFraction(o.h) ||
      o.w === 0 ||
      o.h === 0
    ) {
      throw sdkError(
        VideoBufferErrorCode.INVALID_ARGUMENT,
        `${at} x, y, w, h must be fractions of the frame (0..1, w and h > 0)`
      );
    }
    const opacity = o.opacity ?? 1;
    if (!isFraction(opacity)) {
      throw sdkError(
        VideoBufferErrorCode.INVALID_ARGUMENT,
        `${at}.opacity must be 0..1`
      );
    }
    return {
      image: o.image,
      fromUs: Math.trunc(o.fromUs),
      toUs: Math.trunc(o.toUs),
      x: o.x,
      y: o.y,
      w: o.w,
      h: o.h,
      opacity,
    };
  });
}
