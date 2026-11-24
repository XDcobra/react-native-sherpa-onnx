import { Platform } from 'react-native';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import type { MixPlan } from 'react-native-sherpa-onnx/audiomix';
import type { OfflineVideoBufferRef } from 'react-native-sherpa-onnx/videobuffer';
import type { VideoPreviewComposition } from 'react-native-sherpa-onnx/videopreview';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';

const S = 1_000_000;

export type PreviewPresetId = 'bed' | 'track' | 'overlay';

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

/** The output timeline: 2 s, 0.5 s blank, 2 s, 2 s = 6.5 s. */
export const BED_OUTPUT_US = 6.5 * S;

/** The composition of a preset on the clap clip (`video` is its buffer). */
export function buildPreviewComposition(
  id: PreviewPresetId,
  video: OfflineVideoBufferRef
): VideoPreviewComposition {
  const segments = [
    { fromUs: 2 * S, toUs: 4 * S },
    { blankUs: 0.5 * S },
    { fromUs: 0, toUs: 2 * S },
    { fromUs: 6 * S, toUs: 8 * S },
  ];
  if (id === 'track') return { segments };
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
        startUs: 2.5 * S,
      },
      {
        id: 'clap-c',
        source: { video },
        sourceInUs: 6 * S,
        sourceOutUs: 8 * S,
        startUs: 4.5 * S,
      },
      {
        id: 'music',
        source: { file: bundled('test_wavs/mix_music_stereo.m4a') },
        startUs: 0,
        sourceOutUs: BED_OUTPUT_US,
        gain: 0.25,
        fadeIn: { durationUs: 0.5 * S, curve: 'equalPower' },
        fadeOut: { durationUs: 1 * S, curve: 'sCurve' },
      },
    ],
  };
  return { segments, audio: { mix: plan } };
}
