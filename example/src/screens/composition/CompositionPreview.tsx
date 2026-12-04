import { useCallback, useEffect, useRef, useState } from 'react';
import {
  Platform,
  Pressable,
  StyleSheet,
  Switch,
  Text,
  View,
} from 'react-native';
import {
  createOfflineVideoBufferFromFile,
  releasePipelineVideoBuffer,
  type OfflineVideoBufferRef,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  createVideoPreviewPlayer,
  VideoPreviewView,
  type VideoPreviewPlayer,
  type VideoPreviewStatus,
} from 'react-native-sherpa-onnx/videopreview';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';
import {
  buildPreviewComposition,
  CLAP_CLIP,
  PREVIEW_PRESETS,
  type PreviewPresetId,
} from './compositionPreviewPresets';
import { runSyncRequest, syncRequestExists } from './syncBench';

/** The sync run starts once per app start. */
let autoSyncStarted = false;

/** Readout lines of a status: position, A/V offset and drift, drops, underruns. */
export function describeStatus(s: VideoPreviewStatus): string[] {
  const sy = s.stats.sync;
  const r = s.stats.renderer;
  return [
    `${s.state} · ${(s.positionUs / 1e6).toFixed(2)} / ${(
      (s.durationUs ?? 0) / 1e6
    ).toFixed(2)} s${
      s.composition
        ? ` · ${s.composition.frames} frames, ${s.composition.pieces} pieces, sound ${s.composition.audio}`
        : ''
    }`,
    sy
      ? `A/V offset ${sy.offsetMs.toFixed(
          1
        )} ms (last 1 s, max ${sy.windowMaxAbsMs.toFixed(
          1
        )}) · run mean ${sy.meanMs.toFixed(1)} ms, max ${sy.maxAbsMs.toFixed(
          1
        )} ms · drift ${sy.driftMsPerMin.toFixed(
          2
        )} ms/min · frame ${sy.frameMs.toFixed(1)} ms (${sy.frames} measured)`
      : 'A/V offset: no frame measured yet (+ = the sound is ahead)',
    `${r?.kind ?? '—'} · ${r ? r.fps.toFixed(1) : '—'} fps · presented ${
      r?.framesPresented ?? 0
    } · dropped ${r?.framesDropped ?? 0} · audio underruns ${
      s.stats.audioUnderruns
    }`,
  ];
}

/**
 * A preview of a composition (E5): the preset's segments, blank and sound on
 * the output timeline, with the A/V offset the preview measures against the
 * audio output's own timestamps. A request file starts the long run on its own
 * (`p5-sync/request.json`, see `syncBench.ts`).
 */
export function CompositionPreview(props: { autoSync?: boolean }) {
  const [presetId, setPresetId] = useState<PreviewPresetId>('bed');
  const [loop, setLoop] = useState(true);
  const [player, setPlayer] = useState<VideoPreviewPlayer | null>(null);
  const [lines, setLines] = useState<string[]>(['Press Open to start.']);
  const [busy, setBusy] = useState(false);
  const opened = useRef<{
    video: OfflineVideoBufferRef;
    player: VideoPreviewPlayer;
  } | null>(null);
  const preset = PREVIEW_PRESETS.find((p) => p.id === presetId)!;

  const close = useCallback(async () => {
    const o = opened.current;
    opened.current = null;
    setPlayer(null);
    if (o) {
      await o.player.destroy().catch(() => {});
      await releasePipelineVideoBuffer(o.video).catch(() => {});
    }
  }, []);

  useEffect(() => () => void close(), [close]);

  useEffect(() => {
    if (!props.autoSync || autoSyncStarted) return;
    void (async () => {
      if (!(await syncRequestExists())) return;
      autoSyncStarted = true;
      await close();
      await runSyncRequest(
        (p) => setPlayer(p),
        (l) => setLines(l)
      );
    })();
  }, [props.autoSync, close]);

  useEffect(() => {
    if (!player) return;
    const id = setInterval(() => {
      player
        .getStatus()
        .then((s) => setLines(describeStatus(s)))
        .catch(() => {});
    }, 500);
    return () => clearInterval(id);
  }, [player]);

  const open = useCallback(async () => {
    setBusy(true);
    try {
      await close();
      const video = await createOfflineVideoBufferFromFile(
        fileSourceFromBundledPath(CLAP_CLIP)
      );
      // The compositor from the start: this screen switches presets with
      // `updateComposition`, which a platform-renderer player cannot take.
      const p = await createVideoPreviewPlayer(video, {
        renderer: 'compositor',
        loop,
        composition:
          presetId === 'clip'
            ? undefined
            : buildPreviewComposition(presetId, video),
      });
      opened.current = { video, player: p };
      setPlayer(p);
      setLines(describeStatus(p.initialStatus));
    } catch (e) {
      setLines([`Error: ${e instanceof Error ? e.message : String(e)}`]);
    } finally {
      setBusy(false);
    }
  }, [close, loop, presetId]);

  const run = useCallback(
    async (fn: (p: VideoPreviewPlayer) => Promise<unknown>) => {
      const p = opened.current?.player;
      if (!p) return;
      try {
        await fn(p);
      } catch (e) {
        setLines([`Error: ${e instanceof Error ? e.message : String(e)}`]);
      }
    },
    []
  );

  return (
    <View style={styles.box}>
      <Text style={styles.label}>Preview of a composition</Text>
      <View style={styles.chips}>
        {PREVIEW_PRESETS.map((p) => (
          <Pressable
            key={p.id}
            disabled={busy}
            onPress={() => setPresetId(p.id)}
            style={[styles.chip, p.id === presetId && styles.chipActive]}
          >
            <Text
              style={[
                styles.chipText,
                p.id === presetId && styles.chipTextActive,
              ]}
            >
              {p.label}
            </Text>
          </Pressable>
        ))}
      </View>
      <Text style={styles.hint}>{preset.hint}</Text>
      <View style={styles.row}>
        <Text style={styles.hint}>Loop</Text>
        <Switch value={loop} onValueChange={setLoop} />
      </View>
      <VideoPreviewView
        player={player}
        style={styles.preview}
        resizeMode="contain"
      />
      <View style={styles.buttons}>
        <Btn label="Open" onPress={open} disabled={busy} />
        <Btn label="Play" onPress={() => run((p) => p.play())} />
        <Btn label="Pause" onPress={() => run((p) => p.pause())} />
        <Btn label="0 s" onPress={() => run((p) => p.seekTo(0))} />
        <Btn
          label="2.4 s (blank)"
          onPress={() => run((p) => p.seekTo(2_400_000))}
        />
        <Btn label="Step" onPress={() => run((p) => p.stepFrame(1))} />
        <Btn
          label="Update (no overlay, 1 s blank)"
          onPress={() =>
            run(async (p) => {
              const v = opened.current!.video;
              const c = buildPreviewComposition(presetId, v);
              await p.updateComposition({
                ...c,
                segments: c.segments?.map((s) =>
                  s.blankUs !== undefined ? { blankUs: 1_000_000 } : s
                ),
              });
            })
          }
        />
      </View>
      {lines.map((l, i) => (
        <Text key={`${i}-${l}`} style={styles.mono} selectable>
          {l}
        </Text>
      ))}
    </View>
  );
}

function Btn(props: {
  label: string;
  onPress: () => void;
  disabled?: boolean;
}) {
  return (
    <Pressable
      style={[styles.button, props.disabled && styles.buttonOff]}
      disabled={props.disabled}
      onPress={props.onPress}
    >
      <Text style={styles.buttonText}>{props.label}</Text>
    </Pressable>
  );
}

const styles = StyleSheet.create({
  box: { marginTop: 12, gap: 6 },
  label: { fontSize: 14, fontWeight: '600' },
  hint: { fontSize: 12, color: '#555555' },
  row: { flexDirection: 'row', alignItems: 'center', gap: 8 },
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
  preview: { width: '100%', height: 200, backgroundColor: '#000000' },
  buttons: { flexDirection: 'row', flexWrap: 'wrap', gap: 6 },
  button: {
    backgroundColor: '#222222',
    paddingHorizontal: 10,
    paddingVertical: 8,
    borderRadius: 4,
  },
  buttonOff: { opacity: 0.4 },
  buttonText: { color: '#FFFFFF', fontSize: 13 },
  mono: {
    fontFamily: Platform.OS === 'ios' ? 'Menlo' : 'monospace',
    fontSize: 11,
  },
});
