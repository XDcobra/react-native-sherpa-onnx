import {
  memo,
  useCallback,
  useEffect,
  useMemo,
  useRef,
  useState,
  type ComponentRef,
} from 'react';
import {
  ActivityIndicator,
  PixelRatio,
  Pressable,
  ScrollView,
  StyleSheet,
  Text,
  View,
  type LayoutChangeEvent,
  type NativeScrollEvent,
  type NativeSyntheticEvent,
} from 'react-native';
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
  computeAudioPeaks,
  getAudioPeaksStats,
  type AudioPeaks,
  type AudioPeaksImages,
} from 'react-native-sherpa-onnx/audiopeaks';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';
import { WaveformCanvas } from '../../components/WaveformCanvas';
import {
  readTimelineRequest,
  finishTimelineRequest,
  timelineBaseDir,
  timelineRequestExists,
  writeTimelineResult,
  type TimelineRequest,
} from './timelineBench';

export { timelineRequestExists };

/** One tile of the strip: 10 s of the project. */
const TILE_SEC = 10;
const THUMB_H = 64;
const WAVE_H = 48;

type Settings = {
  pxPerSec: number;
  /** Peak buckets drawn per second of timeline. */
  barsPerSec: number;
  /** One thumbnail every this many seconds. */
  thumbEverySec: number;
  thumbMaxSide: number;
  thumbBatch: number;
};

const DEFAULTS: Settings = {
  pxPerSec: 24,
  barsPerSec: 12,
  thumbEverySec: 5,
  thumbMaxSide: 120,
  thumbBatch: 24,
};

type ThumbBatch = {
  result: RenderVideoThumbnailsResult;
  /** Index of its first thumbnail in the project. */
  first: number;
};

type Project = {
  video: OfflineVideoBufferRef;
  startUs: number;
  durationUs: number;
  /** Where the clip lives on disk when the bench copied it (else bundled). */
  label: string;
};

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

/** Frame times of the JS thread: what the on-screen meter and the bench read. */
class FrameClock {
  frames = 0;
  dts: number[] = [];
  private last = 0;
  private raf = 0;
  private running = false;
  private onTick: Array<(dt: number) => void> = [];
  start() {
    if (this.running) return;
    this.running = true;
    this.last = 0;
    const tick = (t: number) => {
      if (!this.running) return;
      if (this.last > 0) {
        const dt = t - this.last;
        this.frames += 1;
        this.dts.push(dt);
        for (const f of this.onTick) f(dt);
      }
      this.last = t;
      this.raf = requestAnimationFrame(tick);
    };
    this.raf = requestAnimationFrame(tick);
  }
  stop() {
    this.running = false;
    cancelAnimationFrame(this.raf);
  }
  subscribe(f: (dt: number) => void) {
    this.onTick.push(f);
    return () => {
      this.onTick = this.onTick.filter((x) => x !== f);
    };
  }
  /** Marks a phase boundary: the dts since the last mark. */
  take(): number[] {
    const out = this.dts;
    this.dts = [];
    return out;
  }
}

export function summariseFrames(dts: number[]) {
  if (dts.length === 0) {
    return {
      frames: 0,
      seconds: 0,
      fps: 0,
      p50: 0,
      p95: 0,
      p99: 0,
      max: 0,
      over20: 0,
      over33: 0,
    };
  }
  const sorted = [...dts].sort((a, b) => a - b);
  const total = dts.reduce((a, b) => a + b, 0);
  const at = (q: number) =>
    sorted[Math.min(sorted.length - 1, Math.floor(q * sorted.length))]!;
  return {
    frames: dts.length,
    seconds: total / 1000,
    fps: (dts.length * 1000) / total,
    p50: at(0.5),
    p95: at(0.95),
    p99: at(0.99),
    max: sorted[sorted.length - 1]!,
    over20: dts.filter((d) => d > 20).length,
    over33: dts.filter((d) => d > 33.4).length,
  };
}

type TileProps = {
  tile: number;
  left: number;
  tileW: number;
  settings: Settings;
  peaks: AudioPeaks | null;
  waveImage: AudioPeaksImages | null;
  waveRenderer: TimelineRequest['waveRenderer'];
  thumbs: ThumbBatch[];
  /** Bumped when thumbnails or peaks arrive, so tiles redraw. */
  version: number;
  draw: TimelineRequest['draw'];
};

const Tile = memo(function Tile(props: TileProps) {
  const { tile, left, tileW, settings, peaks, thumbs, waveImage } = props;
  const showThumbs = props.draw === 'both' || props.draw === 'thumbs';
  const showPeaks = props.draw === 'both' || props.draw === 'peaks';
  const perTile = TILE_SEC / settings.thumbEverySec;
  const thumbW = tileW / perTile;
  const bucketsPerTile = Math.round(TILE_SEC * settings.barsPerSec);
  const wave = useMemo(() => {
    if (!peaks || !showPeaks || props.waveRenderer !== 'skia') return null;
    const from = tile * bucketsPerTile;
    if (from >= peaks.bucketCount) return null;
    const n = Math.min(bucketsPerTile, peaks.bucketCount - from);
    return { data: peaks.read({ fromBucket: from, bucketCount: n }), n };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [peaks, tile, bucketsPerTile, props.version, showPeaks]);
  const frames: Array<{
    id: RenderVideoThumbnailsResult['image'];
    index: number;
  } | null> = [];
  for (let j = 0; j < perTile; j += 1) {
    const k = tile * perTile + j;
    const b = thumbs.find(
      (t) => k >= t.first && k < t.first + t.result.frames.length
    );
    frames.push(b ? { id: b.result.image, index: k - b.first } : null);
  }
  return (
    <View style={[styles.tile, { left, width: tileW }]}>
      <View style={styles.thumbRow}>
        {frames.map((f, j) =>
          f && showThumbs ? (
            <OfflineImageBufferFrameView
              key={j}
              buffer={f.id}
              frameIndex={f.index}
              resizeMode="cover"
              style={{ width: thumbW, height: THUMB_H }}
            />
          ) : (
            <View key={j} style={[styles.thumbHole, { width: thumbW }]} />
          )
        )}
      </View>
      {showPeaks &&
      props.waveRenderer === 'image' &&
      waveImage &&
      tile < waveImage.images ? (
        <OfflineImageBufferFrameView
          buffer={waveImage.image}
          frameIndex={tile}
          resizeMode="stretch"
          style={{ width: tileW, height: WAVE_H }}
        />
      ) : wave ? (
        <WaveformCanvas
          peaks={wave.data}
          count={wave.n}
          stride={peaks!.floatsPerBucket}
          width={(wave.n / bucketsPerTile) * tileW}
          height={WAVE_H}
        />
      ) : (
        <View style={[styles.waveHole, { width: tileW }]} />
      )}
      <Text style={styles.tileLabel}>{tile * TILE_SEC}s</Text>
    </View>
  );
});

/**
 * Composition timeline strip (S3): the project's thumbnails and audio peaks
 * in a horizontally scrolling strip, with an fps meter. A pool of tiles is
 * reused while scrolling (no mounting); thumbnails come from the compositor
 * (`renderVideoThumbnails`, in batches) and the waveform from
 * `computeAudioPeaks`. `autoRun` runs the request in
 * `s3-timeline/request.json` (see timelineBench.ts).
 */
export function TimelineStrip(props: {
  autoRun?: boolean;
  bundledClip: string;
}) {
  const { autoRun, bundledClip } = props;
  const [settings] = useState(DEFAULTS);
  const [project, setProject] = useState<Project | null>(null);
  const [peaks, setPeaks] = useState<AudioPeaks | null>(null);
  const [waveImage, setWaveImage] = useState<AudioPeaksImages | null>(null);
  const waveImageRef = useRef<AudioPeaksImages | null>(null);
  const [waveRenderer, setWaveRenderer] =
    useState<TimelineRequest['waveRenderer']>('image');
  const [thumbs, setThumbs] = useState<ThumbBatch[]>([]);
  const [version, setVersion] = useState(0);
  const [busy, setBusy] = useState(false);
  const [lines, setLines] = useState<string[]>([
    'Load a project to draw its timeline.',
  ]);
  const [firstTile, setFirstTile] = useState(0);
  const [viewW, setViewW] = useState(360);
  const [meter, setMeter] = useState('JS - fps');
  const [scrolling, setScrolling] = useState(false);
  const [draw, setDraw] = useState<TimelineRequest['draw']>('both');
  const scroller = useRef<ComponentRef<typeof ScrollView>>(null);
  const scrollX = useRef(0);
  const clock = useRef(new FrameClock()).current;
  const projectRef = useRef<Project | null>(null);
  const peaksRef = useRef<AudioPeaks | null>(null);
  const thumbsRef = useRef<ThumbBatch[]>([]);
  const autoScroll = useRef<{ v: number; dir: 1 | -1; dts: number } | null>(
    null
  );
  const started = useRef(false);

  const tileW = TILE_SEC * settings.pxPerSec;
  const durationSec = project ? project.durationUs / 1e6 : 0;
  const tileCount = Math.max(1, Math.ceil(durationSec / TILE_SEC));
  const contentW = tileCount * tileW;
  const slots = Math.min(tileCount, Math.ceil(viewW / tileW) + 2);

  const log = useCallback((s: string) => {
    setLines((l) => [...l.slice(-7), s]);
  }, []);

  // The fps meter: JS frames per second, twice a second.
  useEffect(() => {
    clock.start();
    let n = 0;
    let t0 = 0;
    let worst = 0;
    const off = clock.subscribe((dt) => {
      n += 1;
      worst = Math.max(worst, dt);
      t0 += dt;
      if (t0 >= 500) {
        setMeter(
          `JS ${((n * 1000) / t0).toFixed(1)} fps, worst frame ${worst.toFixed(
            0
          )} ms`
        );
        n = 0;
        t0 = 0;
        worst = 0;
      }
    });
    return () => {
      off();
      clock.stop();
    };
  }, [clock]);

  // Auto-scroll: a JS-driven constant speed, the worst case for frame pacing.
  useEffect(() => {
    let raf = 0;
    let last = 0;
    const tick = (t: number) => {
      const a = autoScroll.current;
      if (a && last > 0) {
        const max = Math.max(0, contentW - viewW);
        let x = scrollX.current + (a.dir * a.v * (t - last)) / 1000;
        if (x >= max) {
          x = max;
          a.dir = -1;
        } else if (x <= 0) {
          x = 0;
          a.dir = 1;
        }
        scroller.current?.scrollTo({ x, animated: false });
        scrollX.current = x;
        const f = Math.floor(x / tileW);
        setFirstTile((cur) => (cur === f ? cur : f));
      }
      last = a ? t : 0;
      raf = requestAnimationFrame(tick);
    };
    raf = requestAnimationFrame(tick);
    return () => cancelAnimationFrame(raf);
  }, [contentW, viewW, tileW]);

  const onScroll = useCallback(
    (e: NativeSyntheticEvent<NativeScrollEvent>) => {
      const x = e.nativeEvent.contentOffset.x;
      scrollX.current = x;
      const f = Math.floor(x / tileW);
      setFirstTile((cur) => (cur === f ? cur : f));
    },
    [tileW]
  );

  const release = useCallback(async () => {
    const p = peaksRef.current;
    const t = thumbsRef.current;
    const pr = projectRef.current;
    const wi = waveImageRef.current;
    waveImageRef.current = null;
    setWaveImage(null);
    peaksRef.current = null;
    thumbsRef.current = [];
    projectRef.current = null;
    setPeaks(null);
    setThumbs([]);
    setProject(null);
    if (wi) await releasePipelineImageBuffer(wi.image).catch(() => {});
    if (p) await p.release().catch(() => {});
    for (const b of t)
      await releasePipelineImageBuffer(b.result.image).catch(() => {});
    if (pr) await releasePipelineVideoBuffer(pr.video).catch(() => {});
  }, []);

  useEffect(
    () => () => {
      release();
    },
    [release]
  );

  /** Opens `path` (or the bundled clip) and loads thumbnails and peaks together. */
  const load = useCallback(
    async (req?: TimelineRequest, onPhase?: (name: string) => void) => {
      setBusy(true);
      await release();
      const timing: Record<string, number> = {};
      const t0 = Date.now();
      const mark = (k: string) => {
        timing[k] = Date.now() - t0;
      };
      try {
        const video = await createOfflineVideoBufferFromFile(
          req
            ? { kind: 'fs', path: `${timelineBaseDir()}/in/${req.clip}` }
            : fileSourceFromBundledPath(bundledClip)
        );
        mark('openMs');
        const startUs = video.info.seekableStartUs ?? 0;
        const endUs = video.info.seekableEndUs ?? startUs;
        const pr: Project = {
          video,
          startUs,
          durationUs: endUs - startUs,
          label: req ? req.clip : bundledClip,
        };
        projectRef.current = pr;
        setProject(pr);
        onPhase?.('opened');
        const secs = pr.durationUs / 1e6;
        const total = Math.max(1, Math.ceil(secs / settings.thumbEverySec));
        const batches: ThumbBatch[] = [];
        let firstThumbMs = 0;
        const thumbsJob = (async () => {
          for (let first = 0; first < total; first += settings.thumbBatch) {
            const n = Math.min(settings.thumbBatch, total - first);
            const times = Array.from({ length: n }, (_, i) =>
              Math.floor(
                startUs + (first + i + 0.5) * settings.thumbEverySec * 1e6
              )
            );
            const r = await renderVideoThumbnails(video, times, {
              maxSide: settings.thumbMaxSide,
            });
            batches.push({ result: r, first });
            thumbsRef.current = [...batches];
            setThumbs([...batches]);
            setVersion((v) => v + 1);
            if (first === 0) {
              firstThumbMs = Date.now() - t0;
              timing.firstThumbBatchMs = firstThumbMs;
              timing.firstThumbBatchNative = r.renderMs;
            }
          }
          mark('allThumbsMs');
        })();
        const peaksJob = (async () => {
          const p = await computeAudioPeaks(
            { video },
            { buckets: Math.max(1, Math.ceil(secs * settings.barsPerSec)) }
          );
          peaksRef.current = p;
          setPeaks(p);
          setVersion((v) => v + 1);
          mark('peaksMs');
          timing.peaksNativeMs = p.computeMs;
          if (!req || req.waveRenderer === 'image') {
            // The waveform of every tile, drawn natively into one image buffer.
            const scale = Math.min(2, Math.max(1, PixelRatio.get()));
            const t1 = Date.now();
            const per = Math.round(TILE_SEC * settings.barsPerSec);
            const imgs = await p.renderImage({
              bucketsPerImage: per,
              images: Math.max(1, Math.ceil(p.bucketCount / per)),
              width: Math.round(settings.pxPerSec * TILE_SEC * scale),
              height: Math.round(WAVE_H * scale),
            });
            waveImageRef.current = imgs;
            setWaveImage(imgs);
            setVersion((v) => v + 1);
            timing.waveImagesMs = Date.now() - t1;
          }
          return p;
        })();
        const results = await Promise.allSettled([thumbsJob, peaksJob]);
        const failed = results.filter(
          (r) => r.status === 'rejected'
        ) as PromiseRejectedResult[];
        mark('loadedMs');
        const stats = await getAudioPeaksStats().catch(() => null);
        const p = peaksRef.current;
        const msg =
          `${pr.label}: ${secs.toFixed(0)} s, ${
            batches.length
          } thumbnail batches in ` +
          `${timing.allThumbsMs ?? '-'} ms (first ${
            timing.firstThumbBatchMs ?? '-'
          } ms), ` +
          `peaks ${
            p
              ? `${p.bucketCount} x ${(p.bucketUs / 1000).toFixed(0)} ms, ${
                  p.byteLength
                } B, ${p.computeMs.toFixed(0)} ms`
              : 'failed'
          }` +
          (failed.length
            ? `; ${failed
                .map((f) => String(f.reason?.message ?? f.reason))
                .join('; ')}`
            : '');
        log(msg);
        onPhase?.('loaded');
        return {
          timing,
          failures: failed.map((f) => String(f.reason?.message ?? f.reason)),
          peaks: p
            ? {
                bucketCount: p.bucketCount,
                bucketUs: p.bucketUs,
                byteLength: p.byteLength,
                computeMs: p.computeMs,
                workingBytes: p.workingBytes,
                decodedFrames: p.decodedFrames,
              }
            : null,
          store: stats,
          thumbBatches: batches.map((b) => ({
            first: b.first,
            count: b.result.frames.length,
            width: b.result.width,
            height: b.result.height,
            renderMs: b.result.renderMs,
            renderer: b.result.renderer,
            decodePath: b.result.decodePath,
          })),
          durationUs: pr.durationUs,
        };
      } finally {
        setBusy(false);
      }
    },
    [bundledClip, log, release, settings]
  );

  const runBench = useCallback(async () => {
    const req = await readTimelineRequest();
    const out: Record<string, unknown> = { request: req };
    const phases: Record<string, ReturnType<typeof summariseFrames>> = {};
    const writeOut = (finished: boolean) =>
      writeTimelineResult({ finished, ...out, phases });
    try {
      await writeOut(false);
      setDraw(req.draw);
      setWaveRenderer(req.waveRenderer);
      clock.take();
      console.log(`[S3] start draw=${req.draw} wave=${req.waveRenderer}`);
      // Scrolling runs through the whole load: the case that matters.
      autoScroll.current = { v: req.scrollDpPerSec, dir: 1, dts: 0 };
      setScrolling(true);
      console.log('[S3] loading begin');
      const loadStart = Date.now();
      const loaded = await load(req);
      out.load = loaded;
      out.loadWallMs = Date.now() - loadStart;
      phases.loading = summariseFrames(clock.take());
      console.log('[S3] loading end');
      await sleep(500);
      clock.take();
      console.log('[S3] steady begin');
      await sleep(req.steadyMs);
      phases.steady = summariseFrames(clock.take());
      console.log('[S3] steady end');
      out.finalStore = await getAudioPeaksStats().catch(() => null);
      autoScroll.current = null;
      setScrolling(false);
      out.ok = loaded.failures.length === 0;
    } catch (e) {
      out.ok = false;
      out.error = e instanceof Error ? e.message : String(e);
      console.log(`[S3] error ${out.error}`);
    } finally {
      autoScroll.current = null;
      setScrolling(false);
      await writeOut(true);
      await finishTimelineRequest();
      console.log('[S3] finished');
    }
  }, [clock, load]);

  useEffect(() => {
    if (autoRun && !started.current) {
      started.current = true;
      runBench();
    }
  }, [autoRun, runBench]);

  const tilesToShow = useMemo(() => {
    const out: Array<{ slot: number; tile: number }> = [];
    for (let i = 0; i < slots; i += 1) {
      const t = firstTile + i;
      if (t < tileCount) out.push({ slot: t % slots, tile: t });
    }
    return out;
  }, [firstTile, slots, tileCount]);

  return (
    <View style={styles.box}>
      <Text style={styles.title}>Timeline strip</Text>
      <Text style={styles.hint}>
        Thumbnails (compositor) and audio peaks of the project, in a strip that
        reuses a few tiles while it scrolls. The meter is the JS thread; the
        display's own frames are read with gfxinfo / SurfaceFlinger (S3).
      </Text>
      <View style={styles.row}>
        <Pressable style={styles.btn} disabled={busy} onPress={() => load()}>
          <Text style={styles.btnText}>Load bundled clip</Text>
        </Pressable>
        <Pressable
          style={[styles.btn, scrolling && styles.btnOn]}
          disabled={!project}
          onPress={() => {
            autoScroll.current = scrolling ? null : { v: 600, dir: 1, dts: 0 };
            setScrolling(!scrolling);
          }}
        >
          <Text style={styles.btnText}>
            {scrolling ? 'Stop scroll' : 'Auto-scroll'}
          </Text>
        </Pressable>
        {busy ? <ActivityIndicator size="small" /> : null}
      </View>
      <Text style={styles.meter}>{meter}</Text>
      <View
        style={styles.strip}
        onLayout={(e: LayoutChangeEvent) =>
          setViewW(e.nativeEvent.layout.width)
        }
      >
        <ScrollView
          ref={scroller}
          horizontal
          showsHorizontalScrollIndicator={false}
          scrollEventThrottle={16}
          onScroll={onScroll}
          overScrollMode="never"
        >
          <View style={{ width: contentW, height: THUMB_H + WAVE_H + 16 }}>
            {tilesToShow.map(({ slot, tile }) => (
              <Tile
                key={slot}
                tile={tile}
                left={tile * tileW}
                tileW={tileW}
                settings={settings}
                peaks={peaks}
                waveImage={waveImage}
                waveRenderer={waveRenderer}
                thumbs={thumbs}
                version={version}
                draw={draw}
              />
            ))}
          </View>
        </ScrollView>
      </View>
      {lines.map((l, i) => (
        <Text key={i} style={styles.mono}>
          {l}
        </Text>
      ))}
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
    paddingHorizontal: 12,
    paddingVertical: 8,
  },
  btnOn: { backgroundColor: '#DC2626' },
  btnText: { color: '#FFFFFF', fontWeight: '600', fontSize: 13 },
  meter: {
    fontSize: 12,
    fontWeight: '700',
    color: '#065F46',
    fontFamily: 'Menlo',
  },
  strip: {
    height: THUMB_H + WAVE_H + 16,
    backgroundColor: '#111827',
    borderRadius: 6,
    overflow: 'hidden',
  },
  tile: { position: 'absolute', top: 0, height: THUMB_H + WAVE_H + 16 },
  thumbRow: { flexDirection: 'row', height: THUMB_H },
  thumbHole: { height: THUMB_H, backgroundColor: '#1F2937' },
  waveHole: { height: WAVE_H, backgroundColor: '#1F2937' },
  tileLabel: { fontSize: 10, color: '#9CA3AF', height: 16 },
  mono: { fontSize: 11, color: '#4B5563', fontFamily: 'Menlo' },
});
