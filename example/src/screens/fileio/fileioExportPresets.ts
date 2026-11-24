import { Platform } from 'react-native';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  createOfflineAudioBufferFromFile,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import {
  getVideoDecoderBudget,
  type ExportVideoOptions,
  type OfflineVideoBufferIdSource,
  type VideoExportContainer,
} from 'react-native-sherpa-onnx/videobuffer';

/**
 * Fixed exportVideo compositions for the File I/O Encode step. Each preset
 * exercises one export option on the selected clip; `all` combines them.
 */
export type FileioExportPresetId =
  | 'plain'
  | 'segments'
  | 'overlay'
  | 'text'
  | 'bufferAudio'
  | 'mixAudio'
  | 'layers'
  | 'all';

export const FILEIO_EXPORT_PRESETS: {
  id: FileioExportPresetId;
  label: string;
  hint: string;
}[] = [
  { id: 'plain', label: 'Plain', hint: 'The whole clip, its own sound.' },
  {
    id: 'segments',
    label: 'Segments + blank',
    hint: 'Reordered ranges with seams inside frames, a 0.26 s blank, a range shorter than a frame.',
  },
  {
    id: 'overlay',
    label: 'Overlay PNG',
    hint: 'test_images/overlay_badge.png (alpha) top right, output 0–1.5 s.',
  },
  {
    id: 'text',
    label: 'Text tracks',
    hint: 'eng (default) and deu, two cues each; codec by container.',
  },
  {
    id: 'bufferAudio',
    label: 'Buffer audio',
    hint: 'Sound from an AudioBuffer of test_wavs/0-en.wav instead of the clip.',
  },
  {
    id: 'mixAudio',
    label: 'Mix audio',
    hint: "audio: { mix }: the stereo music bed under a voice (ducked by 12 dB), the clip's own track faded in at 0.5 s.",
  },
  {
    id: 'layers',
    label: 'Layers',
    hint: 'E24: the clicks clip as a circle top right (its sound at half volume), overlay_badge.png at 70 % bottom left.',
  },
  {
    id: 'all',
    label: 'All',
    hint: 'Segments + blank, overlay, text tracks and buffer audio together.',
  },
];

export type FileioExportPreset = {
  options: Pick<
    ExportVideoOptions,
    'segments' | 'overlays' | 'textTracks' | 'audio' | 'layers'
  >;
  /** Readout lines describing what the preset asked for. */
  summary: string[];
  /** Frees what the preset created (the audio buffer). */
  release: () => Promise<void>;
};

function bundled(path: string): FileSource {
  return Platform.OS === 'android'
    ? { kind: 'app', base: 'apkAsset', path }
    : { kind: 'app', base: 'appBundle', path };
}

const TEXT_CODEC_BY_CONTAINER: Record<VideoExportContainer, string> = {
  mp4: 'mov_text',
  mov: 'mov_text',
  mkv: 'subrip',
  webm: 'webvtt',
};

/** `clipStartUs` / `clipEndUs`: the clip's seekable range. */
export async function buildFileioExportPreset(
  id: FileioExportPresetId,
  clipStartUs: number,
  clipEndUs: number,
  container: VideoExportContainer,
  /** The clip's video buffer, for the mix preset's `{ video }` source. */
  mixVideo?: OfflineVideoBufferIdSource
): Promise<FileioExportPreset> {
  const options: FileioExportPreset['options'] = {};
  const summary: string[] = [
    `preset: ${FILEIO_EXPORT_PRESETS.find((p) => p.id === id)?.label ?? id}`,
  ];
  let audioBuffer: Awaited<
    ReturnType<typeof createOfflineAudioBufferFromFile>
  > | null = null;
  const all = id === 'all';

  if (id === 'segments' || all) {
    const d = clipEndUs - clipStartUs;
    const at = (fraction: number, extraUs: number) =>
      clipStartUs + Math.round(fraction * d) + extraUs;
    options.segments = [
      { fromUs: at(0.55, 10_000), toUs: at(0.75, 10_000) },
      { blankUs: 260_000 },
      { fromUs: at(0.1, 10_000), toUs: at(0.3, 25_000) },
      { fromUs: at(0.4, 5_000), toUs: at(0.4, 9_000) },
      { fromUs: at(0.85, 0), toUs: clipEndUs },
    ];
    summary.push(
      `segments: ${options.segments
        .map((s) =>
          s.blankUs !== undefined
            ? `blank ${s.blankUs}`
            : `[${s.fromUs}, ${s.toUs})`
        )
        .join(' · ')} µs`
    );
  }
  if (id === 'overlay' || all) {
    options.overlays = [
      {
        image: bundled('test_images/overlay_badge.png'),
        fromUs: 0,
        toUs: 1_500_000,
        x: 0.6,
        y: 0.05,
        w: 0.35,
        h: 0.2,
      },
    ];
    summary.push('overlay: overlay_badge.png, output [0, 1500000) µs');
  }
  if (id === 'text' || all) {
    options.textTracks = [
      {
        language: 'eng',
        title: 'English',
        default: true,
        cues: [
          { fromUs: 0, toUs: 1_000_000, text: 'One' },
          { fromUs: 1_000_000, toUs: 2_000_000, text: 'Two' },
        ],
      },
      {
        language: 'deu',
        title: 'Deutsch',
        cues: [
          { fromUs: 0, toUs: 1_000_000, text: 'Eins' },
          { fromUs: 1_000_000, toUs: 2_000_000, text: 'Zwei' },
        ],
      },
    ];
    summary.push(
      `text tracks: eng (default), deu as ${TEXT_CODEC_BY_CONTAINER[container]}`
    );
  }
  if (id === 'mixAudio') {
    // The video clip itself is the third source: its own track, faded in.
    options.audio = {
      mix: {
        clips: [
          {
            id: 'music',
            source: { file: bundled('test_wavs/mix_music_stereo.m4a') },
            startUs: 0,
            gain: 0.6,
            fadeOut: { durationUs: 300_000 },
          },
          {
            id: 'voice',
            source: { file: bundled('test_wavs/0-en.wav') },
            startUs: 200_000,
          },
          ...(mixVideo
            ? [
                {
                  id: 'track',
                  source: { video: mixVideo },
                  startUs: 500_000,
                  sourceInUs: clipStartUs,
                  fadeIn: { durationUs: 200_000, curve: 'equalPower' as const },
                },
              ]
            : []),
        ],
        ducking: [{ targets: ['music'], triggers: ['voice'], amountDb: -12 }],
        durationUs: Math.max(clipEndUs - clipStartUs, 1),
      },
    };
    summary.push(
      'audio: mix of mix_music_stereo.m4a (stereo, ducked -12 dB) + 0-en.wav (mono, centred) + the clip track from 0.5 s'
    );
  }
  if (id === 'layers') {
    const d = Math.max(clipEndUs - clipStartUs, 1);
    options.layers = [
      {
        source: { video: bundled('test_videos/av_clicks_counter.mp4') },
        fromUs: 0,
        toUs: d,
        box: { cx: 0.8, cy: 0.25, w: 0.3 },
        shape: 'circle',
        border: { width: 0.01, color: '#ffffff' },
        volume: 0.5,
      },
      {
        source: { image: bundled('test_images/overlay_badge.png') },
        fromUs: 0,
        toUs: d,
        box: { cx: 0.25, cy: 0.8, w: 0.3 },
        shape: 'round',
        cornerRadius: 0.2,
        opacity: 0.7,
      },
    ];
    summary.push(
      'layers: av_clicks_counter.mp4 circle top right (volume 0.5), overlay_badge.png 70 % bottom left'
    );
    const b = await getVideoDecoderBudget({ width: 1280, height: 720 });
    summary.push(
      `decoder budget (720p H.264): ${b.max} at once (${b.hardware} hardware, ${
        b.software
      } software, ${b.byMemory} by memory; platform: ${
        b.capacity.instances
      } instances, ${b.capacity.fps.toFixed(0)} fps ${b.capacity.source})`
    );
  }
  if (id === 'bufferAudio' || all) {
    audioBuffer = await createOfflineAudioBufferFromFile(
      bundled('test_wavs/0-en.wav'),
      { forceMono: true }
    );
    options.audio = { source: 'buffer', buffer: audioBuffer };
    summary.push('audio: buffer from test_wavs/0-en.wav (mono)');
  }

  return {
    options,
    summary,
    release: async () => {
      if (audioBuffer) {
        await releasePipelineAudioBuffer(audioBuffer).catch(() => {});
      }
    },
  };
}

/**
 * An output time (µs) that shows the preset's composition: the middle of the
 * first blank, else the middle of the first overlay, else 0.
 */
export function presetStillOutputUs(
  options: FileioExportPreset['options']
): number {
  let at = 0;
  for (const s of options.segments ?? []) {
    if (s.blankUs !== undefined) {
      return at + Math.round(s.blankUs / 2);
    }
    if (s.durationUs !== undefined) {
      at += s.durationUs;
      continue;
    }
    at += s.toUs - s.fromUs;
  }
  const o = options.overlays?.[0];
  return o ? Math.round((o.fromUs + o.toUs) / 2) : 0;
}
