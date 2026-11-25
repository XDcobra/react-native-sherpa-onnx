import { useCallback, useEffect, useRef, useState } from 'react';
import {
  Platform,
  ScrollView,
  Text,
  TouchableOpacity,
  View,
} from 'react-native';
import { SafeAreaView } from 'react-native-safe-area-context';
import {
  createAudioMixer,
  type AudioMixer,
  type AudioMixerStatus,
  type MixLevels,
  type MixPlan,
} from 'react-native-sherpa-onnx/audiomix';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  createOfflineVideoBufferFromFile,
  releasePipelineVideoBuffer,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  createVideoPreviewPlayer,
  type VideoPreviewPlayer,
} from 'react-native-sherpa-onnx/videopreview';
import { ExampleVideoPreviewPlayer } from '../../components/ExampleVideoPreviewPlayer';
import { ScreenIntroModal } from '../../components/ScreenIntroModal';
import { TEST_VIDEO_FILES } from '../../videoConfig';
import { loadPlan, PRESETS, type MixPreset, type MixSources } from './presets';
import { styles } from './AudioMixScreen.styles';

function bundled(path: string): FileSource {
  return Platform.OS === 'android'
    ? { kind: 'app', base: 'apkAsset', path }
    : { kind: 'app', base: 'appBundle', path };
}

const LOAD_COUNTS = [4, 8, 16];
const STRETCH_LOAD_COUNTS = [4, 8];

function db(v: number): string {
  return v > 0 ? `${(20 * Math.log10(v)).toFixed(1)} dB` : '-inf';
}

function mb(bytes: number): string {
  return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
}

function Button({
  label,
  onPress,
  active,
  disabled,
}: {
  label: string;
  onPress: () => void;
  active?: boolean;
  disabled?: boolean;
}) {
  return (
    <TouchableOpacity
      accessibilityRole="button"
      accessibilityLabel={label}
      disabled={disabled}
      onPress={onPress}
      style={[
        styles.button,
        active && styles.buttonActive,
        disabled && styles.buttonDisabled,
      ]}
    >
      <Text style={[styles.buttonText, active && styles.buttonTextActive]}>
        {label}
      </Text>
    </TouchableOpacity>
  );
}

export default function AudioMixScreen() {
  const [sources, setSources] = useState<MixSources | null>(null);
  const [preset, setPreset] = useState<MixPreset | 'load'>(PRESETS[0]!);
  const [knob, setKnob] = useState<number>(PRESETS[0]!.knob.initial);
  const [loadCount, setLoadCount] = useState(8);
  const [loadStretched, setLoadStretched] = useState(false);
  const [mixer, setMixer] = useState<AudioMixer | null>(null);
  const [status, setStatus] = useState<AudioMixerStatus | null>(null);
  const [levels, setLevels] = useState<MixLevels[]>([]);
  const [busy, setBusy] = useState<string | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [rendered, setRendered] = useState<string | null>(null);
  const [preview, setPreview] = useState<VideoPreviewPlayer | null>(null);
  const mixerRef = useRef<AudioMixer | null>(null);
  const previewRef = useRef<VideoPreviewPlayer | null>(null);

  // Sources: bundled files and the video clip (its track is a source too).
  useEffect(() => {
    let cancelled = false;
    let video: Awaited<
      ReturnType<typeof createOfflineVideoBufferFromFile>
    > | null = null;
    void (async () => {
      try {
        video = await createOfflineVideoBufferFromFile(
          bundled(TEST_VIDEO_FILES.PREVIEW_H264_AAC)
        );
        if (cancelled) return;
        setSources({
          music: bundled('test_wavs/mix_music_stereo.m4a'),
          speech: bundled('test_wavs/1-two-speakers-en.wav'),
          voice: bundled('test_wavs/0-en.wav'),
          video,
        });
      } catch (e) {
        setError(e instanceof Error ? e.message : String(e));
      }
    })();
    return () => {
      cancelled = true;
      void (async () => {
        await previewRef.current?.destroy().catch(() => {});
        await mixerRef.current?.destroy().catch(() => {});
        if (video) await releasePipelineVideoBuffer(video).catch(() => {});
      })();
    };
  }, []);

  const planFor = useCallback(
    (
      p: MixPreset | 'load',
      k: number,
      count: number,
      stretched: boolean
    ): MixPlan | null => {
      if (!sources) return null;
      return p === 'load'
        ? loadPlan(sources, count, stretched)
        : p.build(sources, k);
    },
    [sources]
  );

  const run = useCallback(async (label: string, fn: () => Promise<void>) => {
    setBusy(label);
    setError(null);
    try {
      await fn();
    } catch (e) {
      const err = e as { code?: string; message?: string };
      setError(`${err.code ? `${err.code}: ` : ''}${err.message ?? String(e)}`);
    } finally {
      setBusy(null);
    }
  }, []);

  const measure = useCallback(async (m: AudioMixer, p: MixPreset | 'load') => {
    if (p === 'load') {
      setLevels(
        await m.measureLevels([{ fromUs: 30_000_000, toUs: 50_000_000 }])
      );
    } else {
      setLevels(await m.measureLevels(p.regions));
    }
  }, []);

  // A new preset builds a new mixer (the previous one is released).
  const selectPreset = useCallback(
    (p: MixPreset | 'load', count = loadCount, stretched = loadStretched) =>
      run('preparing', async () => {
        const k = p === 'load' ? 0 : p.knob.initial;
        const plan = planFor(p, k, count, stretched);
        if (!plan) return;
        if (previewRef.current) {
          await previewRef.current.destroy().catch(() => {});
          previewRef.current = null;
          setPreview(null);
        }
        await mixerRef.current?.destroy().catch(() => {});
        mixerRef.current = null;
        setMixer(null);
        setRendered(null);
        setPreset(p);
        setKnob(k);
        const started = Date.now();
        const m = await createAudioMixer(plan);
        mixerRef.current = m;
        setMixer(m);
        setStatus(await m.getStatus());
        await measure(m, p);
        console.log(
          `[AudioMix] prepared ${
            p === 'load'
              ? `load ${count}${stretched ? ' stretched' : ''}`
              : p.id
          } in ${Date.now() - started} ms`
        );
      }),
    [loadCount, loadStretched, measure, planFor, run]
  );

  useEffect(() => {
    if (sources) void selectPreset(PRESETS[0]!);
    // Only once, when the sources are there.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [sources]);

  // The live knob: updatePlan while playing, no restart.
  const turnKnob = useCallback(
    (value: number) =>
      run('updating', async () => {
        const m = mixerRef.current;
        if (!m || preset === 'load') return;
        const plan = planFor(preset, value, loadCount, loadStretched);
        if (!plan) return;
        const started = Date.now();
        await m.updatePlan(plan);
        console.log(
          `[AudioMix] updatePlan ${preset.knob.label}=${value} in ${
            Date.now() - started
          } ms`
        );
        setKnob(value);
        await measure(m, preset);
      }),
    [loadCount, loadStretched, measure, planFor, preset, run]
  );

  // Readouts while the screen is open.
  useEffect(() => {
    if (!mixer) return undefined;
    let last = 0;
    const t = setInterval(() => {
      void mixer
        .getStatus()
        .then((s) => {
          setStatus(s);
          if (s.state === 'playing' && Date.now() - last > 10_000) {
            last = Date.now();
            console.log(
              `[AudioMix] pos=${(s.positionUs / 1e6).toFixed(1)}s underruns=${
                s.underruns
              } output=${s.outputUnderruns} render=${s.renderMsMean.toFixed(
                3
              )}/${s.renderMsMax.toFixed(3)}ms`
            );
          }
        })
        .catch(() => {});
    }, 500);
    return () => clearInterval(t);
  }, [mixer]);

  const togglePreview = useCallback(
    () =>
      run('preview', async () => {
        const m = mixerRef.current;
        if (!m || !sources) return;
        if (previewRef.current) {
          await m.attachToPreview(null).catch(() => {});
          await previewRef.current.destroy();
          previewRef.current = null;
          setPreview(null);
          return;
        }
        await m.pause().catch(() => {});
        const p = await createVideoPreviewPlayer(sources.video, {
          audio: { source: 'track', required: false },
          progressIntervalMs: 250,
        });
        previewRef.current = p;
        setPreview(p);
        await m.attachToPreview(p);
      }),
    [run, sources]
  );

  const presetId = preset === 'load' ? 'load' : preset.id;

  return (
    <SafeAreaView style={styles.container} edges={['bottom']}>
      <ScreenIntroModal screenId="AudioMix" />
      <ScrollView contentContainerStyle={styles.content}>
        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Preset</Text>
          <View style={styles.row}>
            {PRESETS.map((p) => (
              <Button
                key={p.id}
                label={p.title}
                active={presetId === p.id}
                disabled={!sources || busy != null}
                onPress={() => void selectPreset(p)}
              />
            ))}
          </View>
          <Text style={styles.sectionHint}>
            {preset === 'load'
              ? `Load test: ${loadCount} clip lanes over 10 min (fades, pan, automation, mutes, ducking)${
                  loadStretched
                    ? ', each lane time-stretched at its own speed'
                    : ''
                }.`
              : preset.description}
          </Text>
          <Text style={styles.label}>Load test (CPU, underruns)</Text>
          <View style={styles.row}>
            {LOAD_COUNTS.map((n) => (
              <Button
                key={n}
                label={`${n} clips`}
                active={preset === 'load' && !loadStretched && loadCount === n}
                disabled={!sources || busy != null}
                onPress={() => {
                  setLoadCount(n);
                  setLoadStretched(false);
                  void selectPreset('load', n, false);
                }}
              />
            ))}
          </View>
          <Text style={styles.label}>Load test, time-stretched</Text>
          <View style={styles.row}>
            {STRETCH_LOAD_COUNTS.map((n) => (
              <Button
                key={n}
                label={`${n} stretched`}
                active={preset === 'load' && loadStretched && loadCount === n}
                disabled={!sources || busy != null}
                onPress={() => {
                  setLoadCount(n);
                  setLoadStretched(true);
                  void selectPreset('load', n, true);
                }}
              />
            ))}
          </View>
        </View>

        {error ? (
          <View style={styles.errorBox}>
            <Text style={styles.errorText}>{error}</Text>
          </View>
        ) : null}

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Live</Text>
          <View style={styles.row}>
            <Button
              label="Play mix"
              disabled={!mixer || preview != null}
              onPress={() =>
                void run('play', async () => setStatus(await mixer!.play()))
              }
            />
            <Button
              label="Pause mix"
              disabled={!mixer || preview != null}
              onPress={() =>
                void run('pause', async () => setStatus(await mixer!.pause()))
              }
            />
            <Button
              label="Seek mix to 0"
              disabled={!mixer || preview != null}
              onPress={() =>
                void run('seek', async () => setStatus(await mixer!.seekTo(0)))
              }
            />
            <Button
              label={preview ? 'Detach preview' : 'Play with video preview'}
              disabled={!mixer || preset === 'load'}
              onPress={() => void togglePreview()}
            />
          </View>
          {preset !== 'load' ? (
            <>
              <Text
                style={styles.label}
              >{`${preset.knob.label} (updatePlan while playing)`}</Text>
              <View style={styles.row}>
                {preset.knob.values.map((v) => (
                  <Button
                    key={v}
                    label={String(v)}
                    active={knob === v}
                    disabled={!mixer || busy != null}
                    onPress={() => void turnKnob(v)}
                  />
                ))}
              </View>
            </>
          ) : null}
          {preview ? (
            <ExampleVideoPreviewPlayer
              player={preview}
              onPlayError={(m) => setError(m)}
            />
          ) : null}
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Readouts</Text>
          <Text style={styles.mono}>
            {[
              `busy: ${busy ?? '—'}`,
              `mixer: ${mixer?.mixerId ?? '—'}`,
              `length: ${
                status ? (status.durationUs / 1e6).toFixed(3) : '—'
              } s`,
              `channels: ${status?.channels ?? '—'} @ ${
                status?.sampleRate ?? '—'
              } Hz, clips: ${status?.clips ?? '—'}`,
              `state: ${status?.state ?? '—'}${
                status?.previewPlayerId
                  ? ` (in preview ${status.previewPlayerId})`
                  : ''
              }`,
              `position: ${
                status ? (status.positionUs / 1e6).toFixed(2) : '—'
              } s`,
              `underruns: ${status?.underruns ?? '—'} (output reported: ${
                status?.outputUnderruns ?? '—'
              })`,
              `ahead: ${
                status ? status.aheadMs.toFixed(0) : '—'
              } ms, render 10 ms block: ${
                status
                  ? `${status.renderMsMean.toFixed(
                      3
                    )} / max ${status.renderMsMax.toFixed(3)}`
                  : '—'
              } ms`,
              `plan swaps: ${status?.planSwaps ?? '—'}`,
              `native memory: RAM ${
                status ? mb(status.ramBytes) : '—'
              }, mapped ${status ? mb(status.mappedBytes) : '—'}`,
              ...(mixer?.info.crossfades ?? []).map(
                (x) =>
                  `crossfade ${x.from}→${x.to}: ${(x.startUs / 1e6).toFixed(
                    3
                  )}–${(x.endUs / 1e6).toFixed(3)} s`
              ),
            ].join('\n')}
          </Text>
          <Text style={styles.label}>Peak / RMS per region (L | R)</Text>
          <Text style={styles.mono}>
            {levels.length === 0
              ? '—'
              : levels
                  .map((l, i) => {
                    const name =
                      preset === 'load'
                        ? '30–50 s'
                        : preset.regions[i]?.label ?? `${i}`;
                    return `${name}: peak ${db(l.peak[0])} | ${db(
                      l.peak[1]
                    )}, rms ${db(l.rms[0])} | ${db(l.rms[1])}`;
                  })
                  .join('\n')}
          </Text>
        </View>

        <View style={styles.section}>
          <Text style={styles.sectionTitle}>Output</Text>
          <View style={styles.row}>
            <Button
              label="Render to WAV"
              disabled={!mixer || busy != null || preset === 'load'}
              onPress={() =>
                void run('rendering', async () => {
                  const out = await mixer!.renderToFile(
                    {
                      kind: 'app',
                      // Android: readable with adb for checks (Android/data/<app>/files).
                      base:
                        Platform.OS === 'android' ? 'externalFiles' : 'cache',
                      path: `SherpaOnnxAudioMix/${presetId}.wav`,
                    },
                    'wav'
                  );
                  const where = out.kind === 'fs' ? out.path : out.uri;
                  setRendered(where);
                  console.log(`[AudioMix] rendered ${where}`);
                })
              }
            />
          </View>
          <Text style={styles.mono}>{rendered ?? 'not rendered yet'}</Text>
        </View>
      </ScrollView>
    </SafeAreaView>
  );
}
