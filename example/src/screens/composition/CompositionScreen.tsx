import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  ActivityIndicator,
  Image,
  Platform,
  Pressable,
  ScrollView,
  StyleSheet,
  Switch,
  Text,
  View,
} from 'react-native';
import { SafeAreaView } from 'react-native-safe-area-context';
import { unlink } from '@dr.pogodin/react-native-fs';
import {
  createOfflineVideoBufferFromFile,
  exportVideo,
  exportVideoFrame,
  releasePipelineVideoBuffer,
  getExportOutputSize,
  getHdrExportSupport,
  probeVideo,
  type ExportVideoProgress,
  type VideoExportCodec,
  type VideoExportContainer,
} from 'react-native-sherpa-onnx/videobuffer';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';
import { describeExportReport } from '../fileio/exportReport';
import {
  buildCompositionPreset,
  COMPOSITION_PRESETS,
  type CompositionPresetId,
} from './compositionPresets';
import MemoryPressureReadout from './MemoryPressureReadout';
import {
  matrixRequestExists,
  runExportMatrix,
  type MatrixProgress,
} from './compositionMatrix';
import { CompositionPreview } from './CompositionPreview';
import { PreviewParity } from './PreviewParity';
import { TimelineStrip } from './TimelineStrip';

const BACKGROUND_ID = 'com.xdcobra.sherpaonnxexample.export.g5';
const CODECS: VideoExportCodec[] = ['h264', 'hevc', 'vp9'];
const CONTAINERS: VideoExportContainer[] = ['mp4', 'mov', 'mkv'];
const MAX_SIDES = [0, 1280, 640, 360];
const SLIDER_STEP_US = 100_000;

/** The matrix auto-runs once per app start. */
let autoMatrixStarted = false;

type Props = {
  route?: {
    params?: {
      autoMatrix?: boolean;
      autoTimeline?: boolean;
      autoSync?: boolean;
    };
  };
};

function Chips<T extends string | number>(props: {
  values: T[];
  value: T;
  label: (v: T) => string;
  onChange: (v: T) => void;
  disabled?: boolean;
}) {
  return (
    <View style={styles.chips}>
      {props.values.map((v) => (
        <Pressable
          key={String(v)}
          disabled={props.disabled}
          onPress={() => props.onChange(v)}
          style={[styles.chip, v === props.value && styles.chipActive]}
        >
          <Text
            style={[
              styles.chipText,
              v === props.value && styles.chipTextActive,
            ]}
          >
            {props.label(v)}
          </Text>
        </Pressable>
      ))}
    </View>
  );
}

/** The SDK error code (`VIDEO_CANCELLED`, `VIDEO_EXPORT_...`) and message of a failed call. */
function describeError(e: unknown): string {
  const err = e as { code?: unknown; message?: unknown };
  const message = typeof err?.message === 'string' ? err.message : String(e);
  return typeof err?.code === 'string' && err.code
    ? `${err.code}: ${message}`
    : message;
}

export default function CompositionScreen({ route }: Props) {
  const [presetId, setPresetId] =
    useState<CompositionPresetId>('segmentsBlank');
  const [codec, setCodec] = useState<VideoExportCodec>('h264');
  const [container, setContainer] = useState<VideoExportContainer>('mp4');
  const [maxSide, setMaxSide] = useState(0);
  const [background, setBackground] = useState(false);
  const [sliderUs, setSliderUs] = useState(0);
  const [outputUs, setOutputUs] = useState(0);
  const [busy, setBusy] = useState(false);
  const [readout, setReadout] = useState('Pick a preset and press Export.');
  const [stillPath, setStillPath] = useState<string | null>(null);
  const [matrix, setMatrix] = useState<MatrixProgress | null>(null);
  const abortRef = useRef<AbortController | null>(null);
  const trackWidth = useRef(1);

  const preset = COMPOSITION_PRESETS.find((p) => p.id === presetId)!;
  // E23: the preset's canvas and fit (they do not depend on the clip).
  const presetFraming = buildCompositionPreset(presetId, 0, 0).options;
  // E26: the preset's texts (times are relative, so any clip range builds them).
  const presetTexts = useMemo(
    () => buildCompositionPreset(presetId, 0, 10_000_000).options.texts,
    [presetId]
  );
  // E5: the segments and overlays the parity preview plays and the reference still renders.
  const parityComposition = useMemo(() => {
    const o = buildCompositionPreset(presetId, 0, 5_000_000).options;
    return o.segments || o.overlays
      ? { segments: o.segments, overlays: o.overlays }
      : undefined;
  }, [presetId]);
  // vp9 is written to webm only; webm carries vp9 only.
  const effectiveContainer: VideoExportContainer =
    codec === 'vp9' ? 'webm' : container;

  // Output length of the preset, for the slider range (clip times are
  // relative, so any clip start works).
  useEffect(() => {
    setOutputUs(0);
    setSliderUs(0);
    let cancelled = false;
    (async () => {
      const video = await createOfflineVideoBufferFromFile(
        fileSourceFromBundledPath(preset.clip)
      );
      try {
        const start = video.info.seekableStartUs ?? 0;
        const end = video.info.seekableEndUs ?? start;
        const built = buildCompositionPreset(presetId, start, end);
        if (!cancelled) {
          setOutputUs(built.outputUs);
        }
      } finally {
        await releasePipelineVideoBuffer(video).catch(() => {});
      }
    })().catch(() => {});
    return () => {
      cancelled = true;
    };
  }, [presetId, preset.clip]);

  useEffect(
    () => () => {
      abortRef.current?.abort();
    },
    []
  );

  const withClip = useCallback(
    async <R,>(
      fn: (
        video: Awaited<ReturnType<typeof createOfflineVideoBufferFromFile>>,
        built: ReturnType<typeof buildCompositionPreset>
      ) => Promise<R>
    ): Promise<R> => {
      const video = await createOfflineVideoBufferFromFile(
        fileSourceFromBundledPath(preset.clip)
      );
      try {
        const start = video.info.seekableStartUs ?? 0;
        const built = buildCompositionPreset(
          presetId,
          start,
          video.info.seekableEndUs ?? start
        );
        return await fn(video, built);
      } finally {
        await releasePipelineVideoBuffer(video).catch(() => {});
      }
    },
    [preset.clip, presetId]
  );

  const onExport = useCallback(async () => {
    setBusy(true);
    const abort = new AbortController();
    abortRef.current = abort;
    const phases: string[] = [];
    try {
      const lines = await withClip(async (video, built) => {
        const startedAt = Date.now();
        const result = await exportVideo(
          video,
          {
            kind: 'app',
            base: 'cache',
            path: `SherpaOnnxComposition/composition-${Date.now()}.${effectiveContainer}`,
          },
          effectiveContainer,
          {
            ...built.options,
            codec: built.codec ?? codec,
            maxSide: maxSide > 0 ? maxSide : undefined,
            signal: abort.signal,
            background:
              background && Platform.OS === 'ios'
                ? { identifier: BACKGROUND_ID, title: 'Exporting video' }
                : undefined,
            onProgress: (e: ExportVideoProgress) => {
              if (phases[phases.length - 1] !== e.phase) {
                phases.push(e.phase);
              }
            },
          }
        );
        const wallMs = Date.now() - startedAt;
        let expected = null;
        try {
          // The native size function (E23), what the encoder is sized with.
          expected = await getExportOutputSize(video, {
            maxSide: maxSide > 0 ? maxSide : undefined,
            canvas: built.options.canvas,
          });
        } catch {
          // Readout only.
        }
        // E25: the clip's colour and what keep-HDR can write here.
        const colourLines: string[] = [];
        try {
          const c = (await probeVideo(fileSourceFromBundledPath(preset.clip)))
            .color;
          colourLines.push(
            `clip colour: ${c.curve}, ${c.bitDepth}-bit${
              c.masteringDisplay
                ? `, mastered ${c.masteringDisplay.maxLuminance} cd/m2`
                : ''
            }${c.dolbyVision ? `, Dolby Vision ${c.dolbyVision.profile}` : ''}`
          );
        } catch {
          // Readout only.
        }
        if (built.options.dynamicRange === 'keepHdr') {
          const s = await getHdrExportSupport();
          colourLines.push(
            `getHdrExportSupport: hlg ${s.hlg}, pq ${s.pq}, dolbyVision ${s.dolbyVision} (${s.reason})`
          );
        }
        return [
          `preset: ${preset.label}`,
          ...built.summary,
          ...colourLines,
          `codec ${
            built.codec ?? codec
          }, container ${effectiveContainer}, maxSide ${
            maxSide > 0 ? maxSide : 'off'
          }`,
          `file: ${result.kind === 'fs' ? result.path : result.uri}`,
          `wall: ${wallMs} ms`,
          ...describeExportReport(result.report, expected, phases),
        ];
      });
      setReadout(lines.join('\n'));
    } catch (e) {
      setReadout(`Error\n${describeError(e)}`);
    } finally {
      abortRef.current = null;
      setBusy(false);
    }
  }, [
    withClip,
    effectiveContainer,
    codec,
    maxSide,
    background,
    preset.label,
    preset.clip,
  ]);

  const onStill = useCallback(async () => {
    setBusy(true);
    try {
      const path = await withClip(async (video, built) => {
        const still = await exportVideoFrame(
          video,
          sliderUs,
          {
            kind: 'app',
            base: 'cache',
            path: `SherpaOnnxComposition/still-${Date.now()}.png`,
          },
          {
            format: 'png',
            maxSide: maxSide > 0 ? maxSide : undefined,
            ...built.options,
          }
        );
        return still.kind === 'fs' ? still.path : null;
      });
      setStillPath((prev) => {
        if (prev) {
          unlink(prev).catch(() => {});
        }
        return path;
      });
      setReadout(`Composited still at output time ${sliderUs} µs.`);
    } catch (e) {
      setReadout(`Error\n${describeError(e)}`);
    } finally {
      setBusy(false);
    }
  }, [withClip, sliderUs, maxSide]);

  const onMatrix = useCallback(async () => {
    setBusy(true);
    try {
      if (!(await matrixRequestExists())) {
        setReadout('No g5-matrix/request.json in the app documents directory.');
        return;
      }
      await runExportMatrix(setMatrix);
      setReadout('Matrix finished; see g5-matrix/result.json.');
    } catch (e) {
      setReadout(`Matrix error\n${describeError(e)}`);
      console.log(`[G5-MATRIX] error ${e instanceof Error ? e.message : e}`);
    } finally {
      setBusy(false);
    }
  }, []);

  // The launcher navigates here when a request file exists at app start.
  useEffect(() => {
    if (route?.params?.autoMatrix && !autoMatrixStarted) {
      autoMatrixStarted = true;
      onMatrix();
    }
  }, [route?.params?.autoMatrix, onMatrix]);

  const setFromTouch = (x: number) => {
    const f = Math.min(1, Math.max(0, x / trackWidth.current));
    setSliderUs(Math.round((f * outputUs) / SLIDER_STEP_US) * SLIDER_STEP_US);
  };

  return (
    <SafeAreaView style={styles.root} edges={['bottom']}>
      <ScrollView contentContainerStyle={styles.content}>
        <Text style={styles.label}>Preset</Text>
        <Chips
          values={COMPOSITION_PRESETS.map((p) => p.id)}
          value={presetId}
          label={(v) => COMPOSITION_PRESETS.find((p) => p.id === v)!.label}
          onChange={setPresetId}
          disabled={busy}
        />
        <Text style={styles.hint}>{preset.hint}</Text>

        <Text style={styles.label}>Codec</Text>
        <Chips
          values={CODECS}
          value={codec}
          label={(v) => (v === 'vp9' ? 'vp9 → webm' : v)}
          onChange={setCodec}
          disabled={busy}
        />
        <Text style={styles.label}>Container</Text>
        <Chips
          values={
            codec === 'vp9' ? (['webm'] as VideoExportContainer[]) : CONTAINERS
          }
          value={effectiveContainer}
          label={(v) => v}
          onChange={setContainer}
          disabled={busy}
        />
        <Text style={styles.label}>maxSide</Text>
        <Chips
          values={MAX_SIDES}
          value={maxSide}
          label={(v) => (v === 0 ? 'Off' : String(v))}
          onChange={setMaxSide}
          disabled={busy}
        />
        {Platform.OS === 'ios' && (
          <View style={styles.row}>
            <Text style={styles.label}>iOS background export</Text>
            <Switch value={background} onValueChange={setBackground} />
          </View>
        )}

        <Text style={styles.label}>
          Still at output time: {sliderUs} µs of {outputUs} µs
        </Text>
        <View
          style={styles.track}
          onLayout={(e) => {
            trackWidth.current = e.nativeEvent.layout.width || 1;
          }}
          onStartShouldSetResponder={() => true}
          onMoveShouldSetResponder={() => true}
          onResponderGrant={(e) => setFromTouch(e.nativeEvent.locationX)}
          onResponderMove={(e) => setFromTouch(e.nativeEvent.locationX)}
        >
          <View
            pointerEvents="none"
            style={[
              styles.thumb,
              {
                left: `${outputUs > 0 ? (sliderUs / outputUs) * 100 : 0}%`,
              },
            ]}
          />
        </View>

        <View style={styles.buttons}>
          <Pressable
            style={[styles.button, busy && styles.buttonOff]}
            disabled={busy}
            onPress={onExport}
          >
            <Text style={styles.buttonText}>Export</Text>
          </Pressable>
          <Pressable
            style={[styles.button, busy && styles.buttonOff]}
            disabled={busy}
            onPress={onStill}
          >
            <Text style={styles.buttonText}>Composited still</Text>
          </Pressable>
          <Pressable
            style={styles.button}
            onPress={() => abortRef.current?.abort()}
          >
            <Text style={styles.buttonText}>Cancel</Text>
          </Pressable>
          <Pressable
            style={[styles.button, busy && styles.buttonOff]}
            disabled={busy}
            onPress={onMatrix}
          >
            <Text style={styles.buttonText}>Run export matrix</Text>
          </Pressable>
        </View>

        {busy && <ActivityIndicator style={styles.busy} />}
        {matrix && (
          <Text style={styles.label}>
            Matrix: case {matrix.index}/{matrix.total} {matrix.name}
            {matrix.done ? ' (finished)' : ''}
          </Text>
        )}
        <Text style={styles.readout} selectable>
          {readout}
        </Text>
        <MemoryPressureReadout />
        {stillPath && (
          <Image
            source={{ uri: `file://${stillPath}` }}
            style={styles.still}
            resizeMode="contain"
          />
        )}
        <PreviewParity
          clip={preset.clip}
          timeUs={sliderUs}
          canvas={presetFraming.canvas}
          fit={presetFraming.fit}
          texts={presetTexts}
          composition={parityComposition}
        />
        <CompositionPreview autoSync={route?.params?.autoSync} />
        <TimelineStrip
          autoRun={route?.params?.autoTimeline}
          bundledClip={preset.clip}
        />
      </ScrollView>
    </SafeAreaView>
  );
}

const styles = StyleSheet.create({
  root: { flex: 1, backgroundColor: '#FFFFFF' },
  content: { padding: 16, gap: 8 },
  label: { fontSize: 14, fontWeight: '600', marginTop: 8 },
  hint: { fontSize: 12, color: '#555555' },
  row: {
    flexDirection: 'row',
    alignItems: 'center',
    justifyContent: 'space-between',
  },
  chips: { flexDirection: 'row', flexWrap: 'wrap', gap: 6 },
  chip: {
    borderWidth: 1,
    borderColor: '#999999',
    paddingHorizontal: 10,
    paddingVertical: 6,
    borderRadius: 4,
  },
  chipActive: { backgroundColor: '#007AFF', borderColor: '#007AFF' },
  chipText: { fontSize: 13, color: '#222222' },
  chipTextActive: { color: '#FFFFFF' },
  track: {
    height: 32,
    borderRadius: 4,
    backgroundColor: '#DDDDDD',
    justifyContent: 'center',
  },
  thumb: {
    position: 'absolute',
    width: 8,
    height: 32,
    marginLeft: -4,
    backgroundColor: '#007AFF',
  },
  buttons: { flexDirection: 'row', flexWrap: 'wrap', gap: 8, marginTop: 8 },
  button: {
    backgroundColor: '#222222',
    paddingHorizontal: 12,
    paddingVertical: 10,
    borderRadius: 4,
  },
  buttonOff: { opacity: 0.4 },
  buttonText: { color: '#FFFFFF', fontSize: 14 },
  busy: { marginTop: 8 },
  readout: {
    fontFamily: Platform.OS === 'ios' ? 'Menlo' : 'monospace',
    fontSize: 11,
    marginTop: 8,
  },
  still: { width: '100%', height: 280, backgroundColor: '#000000' },
});
