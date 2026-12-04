import { useCallback, useEffect, useState } from 'react';
import { Pressable, ScrollView, Text, View } from 'react-native';
import { SafeAreaView } from 'react-native-safe-area-context';
import {
  createOfflineVideoBufferFromFile,
  releasePipelineVideoBuffer,
  renderVideoThumbnails,
  type OfflineVideoBufferRef,
  type RenderVideoThumbnailsResult,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  OfflineImageBufferFrameView,
  releasePipelineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import {
  createVideoPreviewPlayer,
  useVideoPreviewStatus,
  VideoPreviewView,
  type VideoPreviewAudioStatus,
  type VideoPreviewAudioUnavailableEvent,
  type VideoPreviewError,
  type VideoPreviewPlayer,
  type VideoPreviewRendererMode,
  type VideoPreviewRendererStats,
} from 'react-native-sherpa-onnx/videopreview';
import { ExampleVideoPreviewPlayer } from '../../components/ExampleVideoPreviewPlayer';
import { ScreenIntroModal } from '../../components/ScreenIntroModal';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';
import { TEST_VIDEO_CODEC_FILES, TEST_VIDEO_FILES } from '../../videoConfig';
import {
  buildCanvas,
  CANVAS_BACKGROUNDS,
  CANVAS_FITS,
  CANVAS_PRESETS,
  describeCanvas,
  type CanvasBackgroundId,
  type CanvasPresetId,
} from '../fileio/canvasPresets';
import {
  probeVideo,
  type ExportVideoFit,
} from 'react-native-sherpa-onnx/videobuffer';
import { benchRequestExists, runPreviewBench } from './previewBench';
import { styles } from './VideoPreviewScreen.styles';
import { previewChecksRequested, runPreviewChecks } from './previewChecks';

/** Clips of both orientations, and the rotated fixtures (E23). */
const CLIPS = [
  {
    id: 'landscape',
    label: 'Landscape 640×360',
    path: TEST_VIDEO_FILES.PREVIEW_H264_AAC,
  },
  {
    id: 'portrait',
    label: 'Portrait (720p rot90)',
    path: TEST_VIDEO_CODEC_FILES.h264_720p_5s_rot90,
  },
  { id: 'rot0', label: 'Rot 0', path: TEST_VIDEO_CODEC_FILES.h264_rot0_wide },
  {
    id: 'rot90',
    label: 'Rot 90',
    path: TEST_VIDEO_CODEC_FILES.h264_rot90_wide,
  },
  {
    id: 'rot180',
    label: 'Rot 180',
    path: TEST_VIDEO_CODEC_FILES.h264_rot180_wide,
  },
  {
    id: 'rot270',
    label: 'Rot 270',
    path: TEST_VIDEO_CODEC_FILES.h264_rot270_wide,
  },
  // E25: HDR / Log test patterns; the preview shows the export's SDR picture.
  { id: 'hdrPq', label: 'HDR PQ', path: TEST_VIDEO_CODEC_FILES.hdr_pq10 },
  { id: 'hdrHlg', label: 'HDR HLG', path: TEST_VIDEO_CODEC_FILES.hdr_hlg10 },
  {
    id: 'appleLog',
    label: 'Apple Log',
    path: TEST_VIDEO_CODEC_FILES.hdr_applelog,
  },
] as const;
type ClipId = (typeof CLIPS)[number]['id'];
const RENDERERS: VideoPreviewRendererMode[] = [
  'auto',
  'compositor',
  'platform',
];
const THUMBNAILS = 6;

/** The bench auto-runs once per app start. */
let autoBenchStarted = false;

type Props = {
  route?: { params?: { autoBench?: boolean } };
};

function describeAudio(audio: VideoPreviewAudioStatus | undefined): string {
  if (audio == null) return '—';
  if (audio.status === 'playing' || audio.status === 'muted') {
    return `${audio.status} ${audio.codec} ${audio.sampleRate}Hz/${audio.channels}ch`;
  }
  if (audio.status === 'unavailable') {
    return `${audio.status} ${audio.reason}`;
  }
  if (audio.status === 'interrupted') {
    return `${audio.status} ${audio.reason}`;
  }
  return audio.status;
}

function ms(v: number | null): string {
  return v == null ? '—' : `${v.toFixed(2)} ms`;
}

function describeRenderer(
  r: VideoPreviewRendererStats | null | undefined
): string[] {
  if (!r) return ['no view attached'];
  const lines = [
    `${r.kind} (asked: ${r.requested})${
      r.fellBack ? ', switched to software' : ''
    }`,
    `dynamic range ${r.dynamicRange}${
      r.dynamicRangeReason ? ` (${r.dynamicRangeReason})` : ''
    }`,
    `fps ${r.fps.toFixed(0)} · presented ${r.framesPresented} · dropped ${
      r.framesDropped
    }` + (r.kind === 'compositor' ? ` · preroll ${r.prerollSkipped}` : ''),
    `decoders: ${
      r.decoders.length
        ? r.decoders.map((d) => `${d.provider} (${d.path})`).join(', ')
        : '—'
    }`,
  ];
  if (r.kind === 'compositor') {
    lines.push(
      `GPU ${ms(r.gpuMsPerFrame)} / frame · render ${ms(
        r.renderMsPerFrame
      )} · bind ${ms(r.bindMsPerFrame)}`,
      `${r.gpu ?? '—'} · canvas ${
        r.canvas ? `${r.canvas.width}×${r.canvas.height}` : '—'
      } · view ${r.view ? `${r.view.width}×${r.view.height}` : '—'}`
    );
  }
  return lines;
}

export default function VideoPreviewScreen({ route }: Props) {
  const [buffer, setBuffer] = useState<OfflineVideoBufferRef | null>(null);
  const [loadError, setLoadError] = useState<string | null>(null);
  const [playError, setPlayError] = useState<string | null>(null);
  const [audioHint, setAudioHint] = useState<string | null>(null);
  const [loading, setLoading] = useState(true);
  const [player, setPlayer] = useState<VideoPreviewPlayer | null>(null);
  const [renderer, setRenderer] = useState<VideoPreviewRendererMode>('auto');
  // E25: SDR (the export's picture) or HDR on an HDR display.
  const [dynamicRange, setDynamicRange] = useState<'sdr' | 'keepHdr'>('sdr');
  const [clipId, setClipId] = useState<ClipId>('landscape');
  const [canvasPreset, setCanvasPreset] = useState<CanvasPresetId>('off');
  const [canvasFit, setCanvasFit] = useState<ExportVideoFit>('fit');
  const [canvasBackground, setCanvasBackground] =
    useState<CanvasBackgroundId>('blur');
  const [videoSizeEvent, setVideoSizeEvent] = useState<string>('—');
  const bundledVideo =
    CLIPS.find((c) => c.id === clipId)?.path ?? CLIPS[0].path;
  // E25: the clip's colour as the compositor reads it.
  const [colourReadout, setColourReadout] = useState<string>('—');
  useEffect(() => {
    let alive = true;
    probeVideo(fileSourceFromBundledPath(bundledVideo))
      .then((p) => {
        if (!alive) return;
        const c = p.color;
        setColourReadout(
          `${c.curve}, ${c.bitDepth}-bit, H.273 ${c.primaries}/${c.transfer}/${
            c.matrix
          }/${c.range}${
            c.masteringDisplay
              ? `, mastered ${c.masteringDisplay.maxLuminance} cd/m2`
              : ''
          }${c.contentLight ? `, MaxCLL ${c.contentLight.maxCll}` : ''}${
            c.dolbyVision ? `, Dolby Vision ${c.dolbyVision.profile}` : ''
          }${
            c.curve === 'sdr' ? '' : ' (tone mapped on the compositor for SDR)'
          }`
        );
      })
      .catch((e: unknown) => {
        if (alive) setColourReadout(`probe failed: ${String(e)}`);
      });
    return () => {
      alive = false;
    };
  }, [bundledVideo]);
  const canvas = buildCanvas(canvasPreset, canvasBackground);
  const [thumbs, setThumbs] = useState<RenderVideoThumbnailsResult | null>(
    null
  );
  const [thumbError, setThumbError] = useState<string | null>(null);
  const [bench, setBench] = useState<string | null>(null);
  const [benchPlayer, setBenchPlayer] = useState<VideoPreviewPlayer | null>(
    null
  );
  const [benchRunning, setBenchRunning] = useState(false);
  // Automated preview checks (a request file): they run instead of the clip.
  const [checks, setChecks] = useState<boolean | null>(null);
  const [checkPlayer, setCheckPlayer] = useState<VideoPreviewPlayer | null>(
    null
  );
  const [checkPlayer2, setCheckPlayer2] = useState<VideoPreviewPlayer | null>(
    null
  );

  useEffect(() => {
    previewChecksRequested()
      .then((requested) => {
        setChecks(requested);
        return requested
          ? runPreviewChecks(
              fileSourceFromBundledPath(TEST_VIDEO_FILES.PREVIEW_H264_AAC),
              setCheckPlayer,
              setCheckPlayer2
            )
          : undefined;
      })
      .catch(() => setChecks(false));
  }, []);

  const onError = useCallback((error: VideoPreviewError) => {
    setPlayError(`${error.code}: ${error.message}`);
  }, []);

  const onAudioUnavailable = useCallback(
    (event: VideoPreviewAudioUnavailableEvent) => {
      setAudioHint(
        `Video continues without sound (${event.reason}: ${event.code}${
          event.codec ? ` ${event.codec}` : ''
        }).`
      );
    },
    []
  );

  // While the bench runs only its players get the view: the screen's own
  // player would take the display decoder between two cases.
  const shown = benchRunning ? benchPlayer : player;
  const status = useVideoPreviewStatus(shown);

  useEffect(() => {
    if (checks !== false) return;
    let cancelled = false;
    let playerLocal: VideoPreviewPlayer | null = null;
    let bufferLocal: OfflineVideoBufferRef | null = null;

    const releaseAll = async () => {
      if (playerLocal) {
        const currentPlayer = playerLocal;
        playerLocal = null;
        try {
          await currentPlayer.destroy();
        } catch {
          // ignore
        }
      }
      if (bufferLocal) {
        const currentBuffer = bufferLocal;
        bufferLocal = null;
        try {
          await releasePipelineVideoBuffer(currentBuffer);
        } catch {
          // ignore
        }
      }
    };

    setLoading(true);
    setLoadError(null);
    setPlayError(null);
    setAudioHint(null);
    setPlayer(null);

    void (async () => {
      try {
        const created = await createOfflineVideoBufferFromFile(
          fileSourceFromBundledPath(bundledVideo)
        );
        bufferLocal = created;
        if (cancelled) {
          await releaseAll();
          return;
        }
        setBuffer(created);
        const createdPlayer = await createVideoPreviewPlayer(created, {
          audio: { source: 'track', required: false },
          progressIntervalMs: 250,
          renderer,
          dynamicRange,
          canvas,
          fit: canvas ? canvasFit : undefined,
          onVideoSizeChanged: (size) =>
            setVideoSizeEvent(`${size.width}×${size.height}`),
          onError,
          onAudioUnavailable,
        });
        playerLocal = createdPlayer;
        if (cancelled) {
          await releaseAll();
          return;
        }
        setPlayer(createdPlayer);
      } catch (e) {
        const message = e instanceof Error ? e.message : String(e);
        if (!cancelled) {
          setLoadError(message);
        }
        await releaseAll();
      } finally {
        if (!cancelled) setLoading(false);
      }
    })();

    return () => {
      cancelled = true;
      void releaseAll();
    };
    // `canvas` is rebuilt from the three choices below on every render.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [
    checks,
    onAudioUnavailable,
    onError,
    renderer,
    dynamicRange,
    bundledVideo,
    canvasPreset,
    canvasFit,
    canvasBackground,
  ]);

  // Timeline thumbnails of the bundled clip (the compositor, read back small).
  useEffect(() => {
    if (!buffer) return undefined;
    let cancelled = false;
    let made: RenderVideoThumbnailsResult | null = null;
    void (async () => {
      try {
        const start = buffer.info.seekableStartUs ?? 0;
        const end = buffer.info.seekableEndUs ?? start;
        const times = Array.from({ length: THUMBNAILS }, (_, i) =>
          Math.floor(start + ((end - start) * (i + 0.5)) / THUMBNAILS)
        );
        made = await renderVideoThumbnails(buffer, times, { maxSide: 120 });
        if (cancelled) {
          await releasePipelineImageBuffer(made.image).catch(() => {});
          return;
        }
        setThumbs(made);
        setThumbError(null);
      } catch (e) {
        if (!cancelled)
          setThumbError(e instanceof Error ? e.message : String(e));
      }
    })();
    return () => {
      cancelled = true;
      if (made) void releasePipelineImageBuffer(made.image).catch(() => {});
      setThumbs(null);
    };
  }, [buffer]);

  const onBench = useCallback(async () => {
    if (!(await benchRequestExists())) {
      setBench('No g6-preview/request.json in the app documents directory.');
      return;
    }
    setBenchRunning(true);
    try {
      await runPreviewBench(setBenchPlayer, setBench);
    } catch (e) {
      setBench(`Bench error: ${e instanceof Error ? e.message : String(e)}`);
      console.log(`[G6-PREVIEW] error ${e instanceof Error ? e.message : e}`);
    } finally {
      setBenchRunning(false);
    }
  }, []);

  // The launcher navigates here when a bench request exists at app start.
  useEffect(() => {
    if (route?.params?.autoBench && !autoBenchStarted) {
      autoBenchStarted = true;
      void onBench();
    }
  }, [route?.params?.autoBench, onBench]);

  // While a bench case plays the view fills the screen on black (no intro modal,
  // no scrolling), so a screenshot shows the picture the preview draws.
  if (benchRunning) {
    return (
      <View style={{ flex: 1, backgroundColor: '#000000' }}>
        <VideoPreviewView
          player={shown}
          style={{ flex: 1 }}
          resizeMode="contain"
        />
      </View>
    );
  }

  // While the preview checks run, their two views are the whole screen (no
  // intro modal, no scrolling): a view scrolled out of sight is not drawn, and
  // an iOS display layer that is not drawn stops taking frames once its queue
  // is full (about 32), so the checks would measure the layout, not the player.
  if (checks) {
    return (
      <View style={styles.checksScreen}>
        <Text style={styles.sectionTitle}>Preview checks</Text>
        <VideoPreviewView player={checkPlayer} style={styles.checkView} />
        <VideoPreviewView player={checkPlayer2} style={styles.checkView} />
      </View>
    );
  }

  return (
    <SafeAreaView style={styles.container} edges={['bottom']}>
      <ScreenIntroModal screenId="VideoPreview" />
      <ScrollView contentContainerStyle={styles.content}>
        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Bundled clip</Text>
          <Text style={styles.sectionHint}>
            Loads the bundled clip as a FileSource (apkAsset / appBundle), then
            createOfflineVideoBufferFromFile and createVideoPreviewPlayer.
          </Text>
          <Text style={styles.mono}>{bundledVideo}</Text>
          <Text style={styles.mono}>colour: {colourReadout}</Text>
          {buffer ? (
            <Text style={styles.mono}>buffer {buffer.bufferId}</Text>
          ) : null}
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Clip</Text>
          <Text style={styles.sectionHint}>
            Landscape and portrait clips and the rotated fixtures: the view
            takes the picture's aspect (the canvas, or the clip's upright size).
          </Text>
          <View style={styles.statusRow}>
            {CLIPS.map((c) => (
              <Pressable
                key={c.id}
                onPress={() => setClipId(c.id)}
                style={[
                  styles.statusChip,
                  c.id === clipId && styles.chipActive,
                ]}
              >
                <Text style={styles.statusValue}>{c.label}</Text>
              </Pressable>
            ))}
          </View>
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Canvas</Text>
          <Text style={styles.sectionHint}>
            createVideoPreviewPlayer({'{'} canvas, fit {'}'}): the preview shows
            what exportVideo makes with the same options. A canvas needs the
            compositor (auto resolves to it).
          </Text>
          <View style={styles.statusRow}>
            {CANVAS_PRESETS.map((p) => (
              <Pressable
                key={p.id}
                onPress={() => setCanvasPreset(p.id)}
                style={[
                  styles.statusChip,
                  p.id === canvasPreset && styles.chipActive,
                ]}
              >
                <Text style={styles.statusValue}>{p.label}</Text>
              </Pressable>
            ))}
          </View>
          {canvasPreset !== 'off' ? (
            <>
              <View style={styles.statusRow}>
                {CANVAS_FITS.map((f) => (
                  <Pressable
                    key={f.id}
                    onPress={() => setCanvasFit(f.id)}
                    style={[
                      styles.statusChip,
                      f.id === canvasFit && styles.chipActive,
                    ]}
                  >
                    <Text style={styles.statusValue}>{f.label}</Text>
                  </Pressable>
                ))}
              </View>
              <View style={styles.statusRow}>
                {CANVAS_BACKGROUNDS.map((b) => (
                  <Pressable
                    key={b.id}
                    onPress={() => setCanvasBackground(b.id)}
                    style={[
                      styles.statusChip,
                      b.id === canvasBackground && styles.chipActive,
                    ]}
                  >
                    <Text style={styles.statusValue}>{b.label}</Text>
                  </Pressable>
                ))}
              </View>
            </>
          ) : null}
          <Text style={styles.mono}>{describeCanvas(canvas, canvasFit)}</Text>
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Renderer</Text>
          <Text style={styles.sectionHint}>
            platform: decoder straight to the view (Android MediaCodec surface)
            / sample buffer layer (iOS), the cheapest, no compositor features ·
            compositor: the GPU compositor, the picture the export makes
            (canvas, texts, HDR tone mapping, captureFrame) · auto: platform,
            unless a canvas, texts, keepHdr or an HDR / Log clip needs the
            compositor.
          </Text>
          <View style={styles.statusRow}>
            {RENDERERS.map((r) => (
              <Pressable
                key={r}
                onPress={() => setRenderer(r)}
                style={[styles.statusChip, r === renderer && styles.chipActive]}
              >
                <Text style={styles.statusValue}>{r}</Text>
              </Pressable>
            ))}
          </View>
          <Text style={styles.sectionHint}>
            Dynamic range (E25): sdr shows an HDR / Log clip as the export's SDR
            picture; keepHdr shows it as HDR on an HDR display (iOS EDR), else
            SDR. The renderer readout says which and why.
          </Text>
          <View style={styles.statusRow}>
            {(['sdr', 'keepHdr'] as const).map((d) => (
              <Pressable
                key={d}
                onPress={() => setDynamicRange(d)}
                style={[
                  styles.statusChip,
                  d === dynamicRange && styles.chipActive,
                ]}
              >
                <Text style={styles.statusValue}>{d}</Text>
              </Pressable>
            ))}
          </View>
        </View>

        {loadError ? (
          <View style={styles.errorBox}>
            <Text style={styles.errorTitle}>Failed to load video</Text>
            <Text style={styles.errorText}>{loadError}</Text>
          </View>
        ) : null}
        {playError ? (
          <View style={styles.errorBox}>
            <Text style={styles.errorTitle}>Player error</Text>
            <Text style={styles.errorText}>{playError}</Text>
          </View>
        ) : null}
        {audioHint ? (
          <View style={styles.hintBox}>
            <Text style={styles.hintText}>{audioHint}</Text>
          </View>
        ) : null}

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Preview</Text>
          <ExampleVideoPreviewPlayer
            player={shown}
            status={status}
            loading={loading}
            onPlayError={(message) => setPlayError(message)}
          />
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Status</Text>
          <View style={styles.statusRow}>
            <View style={styles.statusChip}>
              <Text style={styles.statusLabel}>State</Text>
              <Text style={styles.statusValue}>{status?.state ?? '—'}</Text>
            </View>
            <View style={styles.statusChip}>
              <Text style={styles.statusLabel}>Audio</Text>
              <Text style={styles.statusValue}>
                {describeAudio(status?.audio)}
              </Text>
            </View>
            <View style={styles.statusChip}>
              <Text style={styles.statusLabel}>Frames</Text>
              <Text style={styles.statusValue}>
                {status
                  ? `${status.stats.framesRendered} shown / ${status.stats.framesDropped} drop`
                  : '—'}
              </Text>
            </View>
            <View style={styles.statusChip}>
              <Text style={styles.statusLabel}>A/V offset</Text>
              <Text style={styles.statusValue}>
                {status ? `${status.stats.avOffsetMs} ms` : '—'}
              </Text>
            </View>
          </View>
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Picture size</Text>
          <Text style={styles.mono}>
            status videoSize{' '}
            {status?.videoSize
              ? `${status.videoSize.width}×${status.videoSize.height}`
              : '—'}{' '}
            · onVideoSizeChanged {videoSizeEvent}
          </Text>
          <Text style={styles.mono}>
            canvas{' '}
            {status?.stats.renderer?.canvas
              ? `${status.stats.renderer.canvas.width}×${status.stats.renderer.canvas.height}`
              : '—'}{' '}
            · view{' '}
            {status?.stats.renderer?.view
              ? `${status.stats.renderer.view.width}×${status.stats.renderer.view.height}`
              : '—'}
          </Text>
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Renderer readouts</Text>
          {describeRenderer(status?.stats.renderer).map((line) => (
            <Text key={line} style={styles.mono}>
              {line}
            </Text>
          ))}
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Timeline thumbnails</Text>
          <Text style={styles.sectionHint}>
            renderVideoThumbnails: {THUMBNAILS} frames of the clip rendered
            small by the compositor into one image buffer.
          </Text>
          {thumbs ? (
            <>
              <View style={styles.statusRow}>
                {thumbs.frames.map((f, i) => (
                  <OfflineImageBufferFrameView
                    key={`${f.timeUs}`}
                    buffer={thumbs.image}
                    frameIndex={i}
                    style={styles.thumbnail}
                  />
                ))}
              </View>
              <Text style={styles.mono}>
                {thumbs.frames.length} × {thumbs.width}×{thumbs.height} in{' '}
                {thumbs.renderMs.toFixed(0)} ms · {thumbs.renderer} ·{' '}
                {thumbs.decodePath}
              </Text>
            </>
          ) : (
            <Text style={styles.mono}>{thumbError ?? '…'}</Text>
          )}
        </View>

        {bench ? (
          <View style={styles.section}>
            <Text style={styles.sectionTitle}>Preview bench</Text>
            <Text style={styles.mono}>{bench}</Text>
          </View>
        ) : null}
      </ScrollView>
    </SafeAreaView>
  );
}
