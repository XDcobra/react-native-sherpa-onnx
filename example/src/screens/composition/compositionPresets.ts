import type {
  ExportVideoLayer,
  ExportVideoSourceRect,
  ExportVideoOptions,
  ExportVideoSegment,
  VideoText,
} from 'react-native-sherpa-onnx/videobuffer';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';
import { TEST_LUT_FILES, TEST_VIDEO_CODEC_FILES } from '../../videoConfig';

export type CompositionPresetId =
  | 'segmentsBlank'
  | 'overlay'
  | 'rotated'
  | 'captionsBox'
  | 'wordHighlight'
  | 'textStroke'
  | 'verticalBlur'
  | 'facecam'
  | 'sideBySide'
  | 'grid4'
  | 'imageLayer'
  | 'twoVideos'
  | 'hdrToSdr'
  | 'hdrKeep'
  | 'logLut';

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
  {
    id: 'facecam',
    label: 'Facecam over gameplay (circle, top right)',
    hint: 'E24: 0–4 s of the 720p clip; the 320×240 clicks clip (with its sound) as a circle with a white border top right.',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
  {
    id: 'sideBySide',
    label: 'Side by side',
    hint: 'E24: a 4 s blank with two layers, each a half of the frame: the 720p clip and the portrait (rot90) clip, cropped to the half’s aspect; boxes meet on whole pixels.',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
  {
    id: 'grid4',
    label: 'Grid of 4',
    hint: 'E24: a 4 s blank with four quarter layers: the 720p clip at 0 s and at 2 s, the portrait clip, the clicks clip (each cropped to a quarter’s aspect).',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
  {
    id: 'imageLayer',
    label: 'Image layer with opacity',
    hint: 'E24: 0–3 s of the 720p clip; overlay_badge.png as a rounded layer at 60 % opacity in the middle, turned 10°.',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
  {
    id: 'twoVideos',
    label: 'Two videos one after another',
    hint: 'E15: 0–2 s of the 720p clip, then 0–2 s of the clicks clip (another file, its own sound), filling the frame.',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
  {
    id: 'hdrToSdr',
    label: 'HDR clip → SDR',
    hint: 'E25: the PQ test pattern (mastered at 1000 cd/m2) exported SDR: BT.2390 tone map, BT.2020 → BT.709, 8-bit. The greys roll off above ~95 cd/m2; 1000 cd/m2 is white.',
    clip: TEST_VIDEO_CODEC_FILES.hdr_pq10,
  },
  {
    id: 'hdrKeep',
    label: 'HDR keep',
    hint: 'E25: the HLG pattern with dynamicRange keepHdr: 10-bit HEVC HLG, BT.2020, colr (codec forced to HEVC). Refused with VIDEO_HDR_EXPORT_UNSUPPORTED where getHdrExportSupport() says no (the A03).',
    clip: TEST_VIDEO_CODEC_FILES.hdr_hlg10,
  },
  {
    id: 'logLut',
    label: 'Log + LUT',
    hint: 'E25: the Apple Log greys with the bundled log → 709 LUT on the Apple Log signal (inputSpace appleLog); without a LUT Apple Log is rendered neutrally (diffuse white at HDR reference white).',
    clip: TEST_VIDEO_CODEC_FILES.hdr_applelog,
  },
  {
    id: 'captionsBox',
    label: 'Captions box',
    hint: 'E26: 0–3 s of the 720p clip with a bold white caption on a rounded translucent box (0.3–2.7 s), wrapped at 80 % of the width. Native text, same in the preview and the export.',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
  {
    id: 'wordHighlight',
    label: 'Word highlight',
    hint: 'E26: 0–3 s with a caption whose spoken word gets a green box and dark text, one word every 0.4 s from 0.2 s.',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
  {
    id: 'textStroke',
    label: 'Text with stroke',
    hint: 'E26: 0–3 s with a large stroked, shadowed title, and a second text with emoji and right-to-left script (font fallback, bidi).',
    clip: TEST_VIDEO_CODEC_FILES.h264_720p_5s_b,
  },
];

/** The E26 texts of the text presets (output time = clip time here: the range starts at the clip start). */
function presetTexts(id: CompositionPresetId): VideoText[] | undefined {
  if (id === 'captionsBox') {
    return [
      {
        text: 'Captions can sit on a rounded box that wraps with the text',
        fromUs: 300_000,
        toUs: 2_700_000,
        style: {
          size: 0.055,
          weight: 700,
          color: '#ffffff',
          box: { color: '#0000009e', padding: 0.45, radius: 0.3 },
        },
        position: { x: 0.5, y: 0.86 },
        maxWidth: 0.8,
      },
    ];
  }
  if (id === 'wordHighlight') {
    const words = ['Every', 'spoken', 'word', 'lights', 'up', 'in', 'turn'];
    return [
      {
        text: words.join(' '),
        fromUs: 200_000,
        toUs: 3_000_000,
        style: {
          size: 0.06,
          weight: 700,
          color: '#ffffff',
          shadow: { dy: 0.05, blur: 0.05, color: '#000000d9' },
        },
        position: { x: 0.5, y: 0.8 },
        maxWidth: 0.7,
        words: words.map((_, i) => ({
          fromUs: 200_000 + i * 400_000,
          toUs: 200_000 + (i + 1) * 400_000,
        })),
        highlight: {
          color: '#0a0a0a',
          box: { color: '#30d158', padding: 0.12, radius: 0.2 },
        },
      },
    ];
  }
  if (id === 'textStroke') {
    return [
      {
        text: 'Stroked title',
        fromUs: 0,
        toUs: 3_000_000,
        style: {
          size: 0.11,
          weight: 900,
          color: '#ffffff',
          stroke: { width: 0.09, color: '#000000' },
          shadow: { dy: 0.06, blur: 0.04, color: '#000000a6' },
        },
        position: { x: 0.5, y: 0.45 },
      },
      {
        text: 'Hello \u{1F600} \u05e9\u05dc\u05d5\u05dd',
        fromUs: 500_000,
        toUs: 3_000_000,
        style: {
          size: 0.07,
          weight: 700,
          color: '#ffe066',
          stroke: { width: 0.07, color: '#202020' },
        },
        position: { x: 0.5, y: 0.2 },
      },
    ];
  }
  return undefined;
}

/** The crop of a w x h picture that has the aspect of a tw x th tile (centred). */
export function tileCrop(
  w: number,
  h: number,
  tw: number,
  th: number
): ExportVideoSourceRect {
  const r = th / tw / (h / w); // crop h / crop w
  return r <= 1
    ? { x: 0, y: (1 - r) / 2, w: 1, h: r }
    : { x: (1 - 1 / r) / 2, y: 0, w: 1 / r, h: 1 };
}

/** E24 layers of the layer presets (the clip is the 720p clip: a 1280 x 720 frame). */
function presetLayers(id: CompositionPresetId): ExportVideoLayer[] | undefined {
  const v = (path: string) => ({ video: fileSourceFromBundledPath(path) });
  const clip720 = TEST_VIDEO_CODEC_FILES.h264_720p_5s_b;
  const portrait = TEST_VIDEO_CODEC_FILES.h264_720p_5s_rot90;
  const clicks = TEST_VIDEO_CODEC_FILES.av_clicks_counter;
  const S = 1_000_000;
  if (id === 'facecam') {
    return [
      {
        source: v(clicks),
        fromUs: 0,
        toUs: 4 * S,
        box: { cx: 0.82, cy: 0.24, w: 0.26 },
        shape: 'circle',
        border: { width: 0.012, color: '#ffffff' },
        volume: 1,
      },
    ];
  }
  if (id === 'sideBySide') {
    return [
      {
        source: v(clip720),
        fromUs: 0,
        toUs: 4 * S,
        box: { cx: 0.25, cy: 0.5, w: 0.5 },
        sourceRect: tileCrop(1280, 720, 640, 720),
      },
      {
        source: v(portrait),
        fromUs: 0,
        toUs: 4 * S,
        box: { cx: 0.75, cy: 0.5, w: 0.5 },
        sourceRect: tileCrop(720, 1280, 640, 720),
      },
    ];
  }
  if (id === 'grid4') {
    const tiles: Array<[string, number, number, number]> = [
      [clip720, 1280, 720, 0],
      [clip720, 1280, 720, 2 * S],
      [portrait, 720, 1280, 0],
      [clicks, 320, 240, 0],
    ];
    return tiles.map(([path, w, h, inUs], i) => ({
      source: v(path),
      fromUs: 0,
      toUs: 4 * S,
      sourceInUs: inUs,
      box: { cx: i % 2 === 0 ? 0.25 : 0.75, cy: i < 2 ? 0.25 : 0.75, w: 0.5 },
      sourceRect: tileCrop(w, h, 640, 360),
      volume: 0,
    }));
  }
  if (id === 'imageLayer') {
    return [
      {
        source: {
          image: fileSourceFromBundledPath('test_images/overlay_badge.png'),
        },
        fromUs: 0,
        toUs: 3 * S,
        box: { cx: 0.5, cy: 0.5, w: 0.45, rotation: 10 },
        shape: 'round',
        cornerRadius: 0.15,
        opacity: 0.6,
      },
    ];
  }
  return undefined;
}

export type CompositionBuilt = {
  options: Pick<
    ExportVideoOptions,
    | 'segments'
    | 'overlays'
    | 'canvas'
    | 'fit'
    | 'texts'
    | 'layers'
    | 'lut'
    | 'colorOverride'
    | 'dynamicRange'
    | 'hdrFormat'
  >;
  /** E25: a codec the preset needs (keep-HDR: HEVC). */
  codec?: 'hevc';
  /** Length of the output timeline (µs), without the rounding to frames. */
  outputUs: number;
  summary: string[];
};

function segmentUs(s: ExportVideoSegment): number {
  if (s.blankUs !== undefined) return s.blankUs;
  if (s.durationUs !== undefined) return s.durationUs;
  return s.toUs - s.fromUs;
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
      background: { blur: { radius: 0.04 } },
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
  if (id === 'captionsBox' || id === 'wordHighlight' || id === 'textStroke') {
    options.segments = [{ fromUs: at(0), toUs: at(3) }];
    options.texts = presetTexts(id);
  }
  if (id === 'facecam') {
    options.segments = [{ fromUs: at(0), toUs: at(4) }];
  } else if (id === 'sideBySide' || id === 'grid4') {
    options.segments = [{ blankUs: 4_000_000 }];
  } else if (id === 'imageLayer') {
    options.segments = [{ fromUs: at(0), toUs: at(3) }];
  } else if (id === 'twoVideos') {
    options.segments = [
      { fromUs: at(0), toUs: at(2) },
      {
        fromUs: 0,
        toUs: 2_000_000,
        source: {
          video: fileSourceFromBundledPath(
            TEST_VIDEO_CODEC_FILES.av_clicks_counter
          ),
        },
      },
    ];
  }
  options.layers = presetLayers(id);
  let codec: CompositionBuilt['codec'];
  if (id === 'hdrKeep') {
    options.dynamicRange = 'keepHdr';
    codec = 'hevc';
  } else if (id === 'logLut') {
    options.lut = {
      source: fileSourceFromBundledPath(TEST_LUT_FILES.logTo709),
      inputSpace: 'appleLog',
    };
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
              : s.durationUs !== undefined
              ? `still ${s.durationUs}`
              : `[${s.fromUs}, ${s.toUs})${s.source ? ' of another video' : ''}`
          )
          .join(' · ')} µs`
      : 'segments: none (whole clip)',
    options.layers
      ? `layers: ${options.layers
          .map(
            (l) =>
              `${l.source.image ? 'image' : 'video'} ${l.shape ?? 'rect'} at (${
                l.box.cx
              }, ${l.box.cy}) w ${l.box.w}${
                l.opacity !== undefined && l.opacity < 1
                  ? ` opacity ${l.opacity}`
                  : ''
              }`
          )
          .join(' · ')}`
      : 'layers: none',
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
    options.texts
      ? `texts: ${options.texts
          .map((t) => `"${t.text}" [${t.fromUs}, ${t.toUs}) µs`)
          .join(' · ')}`
      : 'texts: none',
    options.dynamicRange || options.lut
      ? `colour: ${options.dynamicRange ?? 'sdr'}${
          options.lut
            ? `, LUT ${TEST_LUT_FILES.logTo709} (${options.lut.inputSpace})`
            : ''
        }`
      : 'colour: SDR (HDR / Log tone mapped)',
  ];
  return { options, outputUs, summary, codec };
}
