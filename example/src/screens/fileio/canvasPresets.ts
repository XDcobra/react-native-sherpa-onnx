import type {
  ExportVideoCanvas,
  ExportVideoFit,
} from 'react-native-sherpa-onnx/videobuffer';

/**
 * Canvas presets of the File I/O export, the Video preview and Composition
 * screens (E23): the picture's frame, `fit` and the background around it.
 */
export type CanvasPresetId = 'off' | '9:16' | '1:1' | '4:5' | '16:9';
export type CanvasBackgroundId = 'black' | 'blur' | 'colour';

export const CANVAS_PRESETS: {
  id: CanvasPresetId;
  label: string;
  width: number;
  height: number;
}[] = [
  { id: 'off', label: 'Off', width: 0, height: 0 },
  { id: '9:16', label: '9:16', width: 1080, height: 1920 },
  { id: '1:1', label: '1:1', width: 1080, height: 1080 },
  { id: '4:5', label: '4:5', width: 1080, height: 1350 },
  { id: '16:9', label: '16:9', width: 1920, height: 1080 },
];

export const CANVAS_FITS: { id: ExportVideoFit; label: string }[] = [
  { id: 'fill', label: 'Fill (cover)' },
  { id: 'fit', label: 'Fit (contain)' },
];

export const CANVAS_BACKGROUNDS: { id: CanvasBackgroundId; label: string }[] = [
  { id: 'black', label: 'Black' },
  { id: 'blur', label: 'Blur' },
  { id: 'colour', label: 'Colour' },
];

/** The colour of the `colour` background. */
export const CANVAS_COLOUR = '#1d4ed8';
/** Gaussian sigma of the `blur` background, a fraction of the canvas's shorter side. */
export const CANVAS_BLUR_RADIUS = 0.04;

/** The `canvas` option for a preset and a background; `undefined` for Off. */
export function buildCanvas(
  preset: CanvasPresetId,
  background: CanvasBackgroundId
): ExportVideoCanvas | undefined {
  const p = CANVAS_PRESETS.find((c) => c.id === preset);
  if (!p || p.width === 0) {
    return undefined;
  }
  return {
    width: p.width,
    height: p.height,
    background:
      background === 'blur'
        ? { blur: { radius: CANVAS_BLUR_RADIUS } }
        : { color: background === 'colour' ? CANVAS_COLOUR : '#000000' },
  };
}

/** One line for the readouts: `canvas 1080×1920, fit, blur 40`. */
export function describeCanvas(
  canvas: ExportVideoCanvas | undefined,
  fit: ExportVideoFit | undefined
): string {
  if (!canvas) {
    return 'canvas: off';
  }
  const bg = canvas.background;
  const background = bg?.blur
    ? `blur ${bg.blur.radius}`
    : `colour ${bg?.color ?? '#000000'}`;
  return `canvas: ${canvas.width}×${canvas.height}, ${
    fit ?? 'fill'
  }, ${background}`;
}
