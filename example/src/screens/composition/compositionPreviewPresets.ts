import { Platform } from 'react-native';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import type { MixPlan } from 'react-native-sherpa-onnx/audiomix';
import type { OfflineVideoBufferRef } from 'react-native-sherpa-onnx/videobuffer';
import type { VideoPreviewComposition } from 'react-native-sherpa-onnx/videopreview';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';

const S = 1_000_000;

export type PreviewPresetId =
  | 'bed'
  | 'track'
  | 'overlay'
  | 'long'
  | 'clip'
  | 'parity'
  | 'layers';

export const CLAP_CLIP = 'test_videos/clap_sync_10s.mp4';

export const PREVIEW_PRESETS: {
  id: PreviewPresetId;
  label: string;
  hint: string;
}[] = [
  {
    id: 'bed',
    label: 'Segments + blank + music bed',
    hint: 'The clap clip (a white flash and a click every 2 s): 2–4 s, a 0.5 s blank, 0–2 s, 6–8 s; the clip’s own sound under a quiet music bed (a mix plan the preview plays).',
  },
  {
    id: 'long',
    label: 'Long run (the bed, repeated)',
    hint: 'The same 6.5 s pattern repeated for the length of the run (a seam every 2 s), one composition, no loop: the sound and the picture cross hundreds of seams.',
  },
  {
    id: 'parity',
    label: 'Parity (segments, blank, overlay, no sound)',
    hint: 'The same segments with an overlay over output 1.8–3.0 s (across a segment end, the blank and the seam after it): the picture checks compare it against exportVideoFrame.',
  },
  {
    id: 'clip',
    label: 'Plain clip (no composition)',
    hint: 'The clap clip as it is, with its own track: the preview before compositions, for the A/V offset to compare with.',
  },
  {
    id: 'track',
    label: 'Segments + blank (clip sound)',
    hint: 'The same segments with the clip’s own track cut like the picture, no mix.',
  },
  {
    id: 'overlay',
    label: 'Segments + blank + overlay',
    hint: 'The same segments, no sound, overlay_badge.png top right over output 0.2–1.4 s (also over the blank).',
  },
];

function bundled(path: string): FileSource {
  return Platform.OS === 'android'
    ? { kind: 'app', base: 'apkAsset', path }
    : { kind: 'app', base: 'appBundle', path };
}

/**
 * S6: the whole clip (`clipUs` long) with one video layer per file of
 * `layers`, in a row of boxes 0.3 of the frame wide (a second row from the
 * fourth), the clip's own sound. Every layer decodes in a session of its own.
 */
export function buildLayersComposition(
  clipUs: number,
  layers: FileSource[]
): VideoPreviewComposition {
  return {
    segments: [{ fromUs: 0, toUs: clipUs }],
    layers: layers.map((file, i) => ({
      source: { video: file },
      fromUs: 0,
      toUs: clipUs,
      box: {
        cx: 0.2 + 0.3 * (i % 3),
        cy: i < 3 ? 0.27 : 0.73,
        w: 0.3,
      },
      shape: i % 3 === 1 ? ('circle' as const) : ('round' as const),
      cornerRadius: 0.15,
      border: { width: 0.008, color: '#ffffff' },
      volume: 0,
    })),
  };
}

/** The output timeline: 2 s, 0.5 s blank, 2 s, 2 s = 6.5 s. */
export const BED_OUTPUT_US = 6.5 * S;

/** The composition of a preset on the clap clip (`video` is its buffer); `repeatMs`: the length of the `long` preset. */
export function buildPreviewComposition(
  id: PreviewPresetId,
  video: OfflineVideoBufferRef,
  repeatMs = 60_000,
  /** The blank's length (µs); the bed's clips move with it. */
  blankUs = 0.5 * S,
  /** An overlay over the preset (the update checks swap it while playing). */
  overlay?: { x: number; y: number }
): VideoPreviewComposition {
  const segments: VideoPreviewComposition['segments'] = [
    { fromUs: 2 * S, toUs: 4 * S },
    { blankUs },
    { fromUs: 0, toUs: 2 * S },
    { fromUs: 6 * S, toUs: 8 * S },
  ];
  const withOverlay = (c: VideoPreviewComposition): VideoPreviewComposition =>
    overlay
      ? {
          ...c,
          overlays: [
            {
              image: fileSourceFromBundledPath('test_images/overlay_badge.png'),
              fromUs: 0,
              toUs: 6 * S,
              x: overlay.x,
              y: overlay.y,
              w: 0.3,
              h: 0.2,
            },
          ],
        }
      : c;
  if (id === 'long') {
    const times = Math.max(1, Math.ceil((repeatMs * 1000) / BED_OUTPUT_US));
    const longSegments = Array.from({ length: times }, () => segments).flat();
    const clips: MixPlan['clips'] = [];
    for (let i = 0; i < times; i += 1) {
      const at = i * BED_OUTPUT_US;
      clips.push(
        {
          id: `a${i}`,
          source: { video },
          sourceInUs: 2 * S,
          sourceOutUs: 4 * S,
          startUs: at,
        },
        {
          id: `b${i}`,
          source: { video },
          sourceInUs: 0,
          sourceOutUs: 2 * S,
          startUs: at + 2.5 * S,
        },
        {
          id: `c${i}`,
          source: { video },
          sourceInUs: 6 * S,
          sourceOutUs: 8 * S,
          startUs: at + 4.5 * S,
        },
        {
          id: `m${i}`,
          source: { file: bundled('test_wavs/mix_music_stereo.m4a') },
          startUs: at,
          sourceOutUs: BED_OUTPUT_US,
          gain: 0.25,
          fadeIn: { durationUs: 0.5 * S, curve: 'equalPower' },
          fadeOut: { durationUs: 1 * S, curve: 'sCurve' },
        }
      );
    }
    return { segments: longSegments, audio: { mix: { clips } } };
  }
  if (id === 'track' || id === 'clip') return withOverlay({ segments });
  if (id === 'parity') {
    return {
      segments,
      audio: { source: 'none' },
      overlays: [
        {
          image: fileSourceFromBundledPath('test_images/overlay_badge.png'),
          fromUs: 1.8 * S,
          toUs: 3.0 * S,
          x: 0.55,
          y: 0.1,
          w: 0.4,
          h: 0.25,
          opacity: 0.9,
        },
      ],
    };
  }
  if (id === 'overlay') {
    return {
      segments,
      audio: { source: 'none' },
      overlays: [
        {
          image: fileSourceFromBundledPath('test_images/overlay_badge.png'),
          fromUs: 0.2 * S,
          toUs: 1.4 * S,
          x: 0.6,
          y: 0.05,
          w: 0.35,
          h: 0.2,
        },
      ],
    };
  }
  const plan: MixPlan = {
    clips: [
      {
        id: 'clap-a',
        source: { video },
        sourceInUs: 2 * S,
        sourceOutUs: 4 * S,
        startUs: 0,
      },
      {
        id: 'clap-b',
        source: { video },
        sourceInUs: 0,
        sourceOutUs: 2 * S,
        startUs: 2 * S + blankUs,
      },
      {
        id: 'clap-c',
        source: { video },
        sourceInUs: 6 * S,
        sourceOutUs: 8 * S,
        startUs: 4 * S + blankUs,
      },
      {
        id: 'music',
        source: { file: bundled('test_wavs/mix_music_stereo.m4a') },
        startUs: 0,
        sourceOutUs: 6 * S + blankUs,
        gain: 0.25,
        fadeIn: { durationUs: 0.5 * S, curve: 'equalPower' },
        fadeOut: { durationUs: 1 * S, curve: 'sCurve' },
      },
    ],
  };
  return withOverlay({ segments, audio: { mix: plan } });
}
