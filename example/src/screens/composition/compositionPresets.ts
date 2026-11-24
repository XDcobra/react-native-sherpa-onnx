import type {
  ExportVideoOptions,
  ExportVideoSegment,
} from 'react-native-sherpa-onnx/videobuffer';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';
import { TEST_VIDEO_CODEC_FILES } from '../../videoConfig';

export type CompositionPresetId =
  | 'segmentsBlank'
  | 'overlay'
  | 'rotated'
  | 'verticalBlur';

export const COMPOSITION_PRESETS: {
  id: CompositionPresetId;
  label: string;
  hint: string;
  clip: string;
}[] = [
  {
    id: 'segmentsBlank',
    label: 'Segments + blank',
    hint: 'Clip ranges 2–3 s, then a 0.5 s blank, then 0–1 s, then 3.5–4 s of the 720p 5 s clip.',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
  {
    id: 'overlay',
    label: 'Overlay',
    hint: '0–1 s of the 720p clip, a 0.8 s blank; overlay_badge.png top right over output 0.2–1.4 s (over the picture and over the blank).',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
  {
    id: 'rotated',
    label: 'Rotated clip',
    hint: 'The whole 720p clip with display rotation 90 (720×1280 upright).',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_rot90,
  },
  {
    id: 'verticalBlur',
    label: 'Vertical with blur',
    hint: 'The landscape 720p clip on a 1080×1920 canvas: 0–2 s fitted over its own blurred copy, then 2–4 s filled and zoomed 1.6× (crop).',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
];

export type CompositionBuilt = {
  options: Pick<ExportVideoOptions, 'segments' | 'overlays' | 'canvas' | 'fit'>;
  /** Length of the output timeline (µs), without the rounding to frames. */
  outputUs: number;
  summary: string[];
};

function segmentUs(s: ExportVideoSegment): number {
  return s.blankUs !== undefined ? s.blankUs : s.toUs - s.fromUs;
}

/** `clipStartUs` / `clipEndUs`: the clip's seekable range. */
export function buildCompositionPreset(
  id: CompositionPresetId,
  clipStartUs: number,
  clipEndUs: number
): CompositionBuilt {
  const at = (sec: number) =>
    Math.min(clipEndUs, clipStartUs + Math.round(sec * 1_000_000));
  const options: CompositionBuilt['options'] = {};
  if (id === 'segmentsBlank') {
    options.segments = [
      { fromUs: at(2), toUs: at(3) },
      { blankUs: 500_000 },
      { fromUs: at(0), toUs: at(1) },
      { fromUs: at(3.5), toUs: at(4) },
    ];
  } else if (id === 'verticalBlur') {
    options.canvas = {
      width: 1080,
      height: 1920,
      background: { blur: { radius: 40 } },
    };
    options.fit = 'fit';
    options.segments = [
      { fromUs: at(0), toUs: at(2) },
      { fromUs: at(2), toUs: at(4), fit: 'fill', crop: { zoom: 1.6, x: 0.3 } },
    ];
  } else if (id === 'overlay') {
    options.segments = [{ fromUs: at(0), toUs: at(1) }, { blankUs: 800_000 }];
    options.overlays = [
      {
        image: fileSourceFromBundledPath('test_images/overlay_badge.png'),
        fromUs: 200_000,
        toUs: 1_400_000,
        x: 0.6,
        y: 0.05,
        w: 0.35,
        h: 0.2,
      },
    ];
  }
  const outputUs = options.segments
    ? options.segments.reduce((sum, s) => sum + segmentUs(s), 0)
    : clipEndUs - clipStartUs;
  const summary = [
    options.segments
      ? `segments: ${options.segments
          .map((s) =>
            s.blankUs !== undefined
              ? `blank ${s.blankUs}`
              : `[${s.fromUs}, ${s.toUs})`
          )
          .join(' · ')} µs`
      : 'segments: none (whole clip)',
    options.overlays
      ? `overlay: overlay_badge.png, output [${options.overlays[0]!.fromUs}, ${
          options.overlays[0]!.toUs
        }) µs`
      : 'overlay: none',
    options.canvas
      ? `canvas: ${options.canvas.width}×${options.canvas.height}, ${
          options.fit ?? 'fill'
        }, ${
          options.canvas.background?.blur
            ? `blur ${options.canvas.background.blur.radius}`
            : 'solid colour'
        }`
      : 'canvas: off',
  ];
  return { options, outputUs, summary };
}
