import { useCallback, useEffect, useRef, useState } from 'react';
import {
  ActivityIndicator,
  Pressable,
  StyleSheet,
  Text,
  View,
} from 'react-native';
import {
  computeAudioPeaks,
  getAudioPeaksStats,
  type AudioPeaks,
} from 'react-native-sherpa-onnx/audiopeaks';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import { WaveformCanvas } from '../../components/WaveformCanvas';

/** Bucket lengths shown, shortest first: each is computed natively on its own. */
const BUCKET_MS = [10, 50, 250, 1000];
const DRAW_BUCKETS = 160;
const DRAW_WIDTH = 300;
const DRAW_HEIGHT = 48;

type Row = {
  label: string;
  peaks: AudioPeaks;
  /** The slice that is drawn: at most DRAW_BUCKETS, merged natively. */
  drawn: Float32Array;
  drawnCount: number;
  copyMs: number;
};

function fmtBytes(n: number): string {
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KiB`;
  return `${(n / 1024 / 1024).toFixed(2)} MiB`;
}

/**
 * Audio peaks (E11) at several bucket sizes: the peaks stay native, the
 * panel copies a slice of each into one reused Float32Array to draw it, and
 * shows how long the computation took and how much native memory it held.
 */
export function PeaksPanel(props: { fileSource: FileSource | null }) {
  const { fileSource } = props;
  const [rows, setRows] = useState<Row[]>([]);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [store, setStore] = useState<string>('');
  const [stereo, setStereo] = useState(false);
  const held = useRef<AudioPeaks[]>([]);
  const scratch = useRef(new Float32Array(DRAW_BUCKETS * 4));

  const releaseAll = useCallback(async () => {
    const list = held.current;
    held.current = [];
    await Promise.all(list.map((p) => p.destroy().catch(() => {})));
  }, []);

  useEffect(
    () => () => {
      releaseAll();
    },
    [releaseAll]
  );

  const run = useCallback(async () => {
    if (!fileSource) return;
    setBusy(true);
    setError(null);
    try {
      await releaseAll();
      const next: Row[] = [];
      const jobs: Array<{
        label: string;
        opts: { bucketUs?: number; buckets?: number };
      }> = [
        ...BUCKET_MS.map((ms) => ({
          label: `${ms} ms buckets`,
          opts: { bucketUs: ms * 1000 },
        })),
        { label: `${DRAW_BUCKETS} buckets`, opts: { buckets: DRAW_BUCKETS } },
      ];
      for (const job of jobs) {
        const peaks = await computeAudioPeaks(
          { file: fileSource },
          { ...job.opts, channels: stereo ? 2 : 1 }
        );
        held.current.push(peaks);
        // One reused array: merge neighbours natively so every row fits the view.
        const merge = Math.max(1, Math.ceil(peaks.bucketCount / DRAW_BUCKETS));
        const t0 = Date.now();
        const drawnCount = peaks.copyInto(scratch.current, {
          mergeBuckets: merge,
          bucketCount: DRAW_BUCKETS,
        });
        const copyMs = Date.now() - t0;
        next.push({
          label: job.label,
          peaks,
          drawn: scratch.current.slice(0, drawnCount * peaks.floatsPerBucket),
          drawnCount,
          copyMs,
        });
      }
      setRows(next);
      const st = await getAudioPeaksStats();
      setStore(`${st.count} results, ${fmtBytes(st.bytes)} native`);
    } catch (e) {
      setError(e instanceof Error ? e.message : String(e));
    } finally {
      setBusy(false);
    }
  }, [fileSource, releaseAll, stereo]);

  return (
    <View style={styles.box}>
      <Text style={styles.title}>Audio peaks</Text>
      <Text style={styles.hint}>
        Streaming min / max per bucket, natively: the decoded audio is never
        kept. Peaks stay native; a slice is copied into a reused array to draw.
      </Text>
      <View style={styles.row}>
        <Pressable
          style={[styles.btn, !fileSource && styles.btnOff]}
          disabled={!fileSource || busy}
          onPress={run}
        >
          <Text style={styles.btnText}>Compute peaks</Text>
        </Pressable>
        <Pressable
          style={[styles.chip, stereo && styles.chipOn]}
          onPress={() => setStereo((s) => !s)}
        >
          <Text style={styles.chipText}>{stereo ? 'stereo' : 'mono'}</Text>
        </Pressable>
        {busy ? <ActivityIndicator size="small" /> : null}
      </View>
      {error ? <Text style={styles.err}>{error}</Text> : null}
      {rows.map((r) => (
        <View key={r.label} style={styles.item}>
          <Text style={styles.label}>{r.label}</Text>
          <WaveformCanvas
            peaks={r.drawn}
            count={r.drawnCount}
            stride={r.peaks.floatsPerBucket}
            width={DRAW_WIDTH}
            height={DRAW_HEIGHT}
          />
          <Text style={styles.mono}>
            {r.peaks.bucketCount} buckets × {r.peaks.bucketUs / 1000} ms ·{' '}
            {fmtBytes(r.peaks.byteLength)} result ·{' '}
            {r.peaks.computeMs.toFixed(0)} ms · working{' '}
            {fmtBytes(r.peaks.workingBytes)} · copy {r.copyMs} ms
          </Text>
        </View>
      ))}
      {store ? <Text style={styles.mono}>{store}</Text> : null}
    </View>
  );
}

const styles = StyleSheet.create({
  box: {
    backgroundColor: '#FFFFFF',
    borderRadius: 12,
    borderWidth: 1,
    borderColor: '#E5E7EB',
    padding: 14,
    gap: 10,
  },
  title: { fontSize: 15, fontWeight: '700', color: '#111827' },
  hint: { fontSize: 13, color: '#6B7280', lineHeight: 18 },
  row: { flexDirection: 'row', alignItems: 'center', gap: 10 },
  btn: {
    backgroundColor: '#007AFF',
    borderRadius: 8,
    paddingHorizontal: 14,
    paddingVertical: 8,
  },
  btnOff: { opacity: 0.4 },
  btnText: { color: '#FFFFFF', fontWeight: '600' },
  chip: {
    borderRadius: 16,
    borderWidth: 1,
    borderColor: '#D1D5DB',
    paddingHorizontal: 12,
    paddingVertical: 6,
  },
  chipOn: { backgroundColor: '#DBEAFE', borderColor: '#2563EB' },
  chipText: { fontSize: 13, color: '#111827' },
  item: { gap: 4 },
  label: { fontSize: 13, fontWeight: '600', color: '#374151' },
  mono: { fontSize: 11, color: '#4B5563', fontFamily: 'Menlo' },
  err: { fontSize: 13, color: '#B91C1C' },
});
