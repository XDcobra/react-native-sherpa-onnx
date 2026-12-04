import { Platform } from 'react-native';
import {
  DocumentDirectoryPath,
  ExternalDirectoryPath,
  exists,
  moveFile,
  readFile,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import {
  createEmptyLiveVideoBuffer,
  createOfflineVideoBufferFromFile,
  exportVideo,
  finalizeLiveVideoBuffer,
  getPipelineVideoBufferInfo,
  ingestFileToLiveVideoBuffer,
  releasePipelineVideoBuffer,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  createVideoPreviewPlayer,
  type VideoPreviewEventOf,
  type VideoPreviewEventType,
  type VideoPreviewPlayer,
  type VideoPreviewPlayerOptions,
  type VideoPreviewRendererMode,
  type VideoPreviewSeekResult,
} from 'react-native-sherpa-onnx/videopreview';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  createEmptyLiveImageBuffer,
  finalizeLiveImageBuffer,
  getPipelineImageBufferInfo,
  ingestFileToLiveImageBuffer,
  releasePipelineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import {
  configureCodecs,
  getCodecInfo,
  type CodecResource,
} from 'react-native-sherpa-onnx/codec';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';
import { TEST_VIDEO_CODEC_FILES, TEST_VIDEO_FILES } from '../../videoConfig';

/**
 * Automated checks of the preview's create options, seek results and live
 * behaviour. A request file `preview-checks/request.json` in the app's
 * documents directory (Android: `/sdcard/Android/data/<package>/files/`)
 * opens the Video preview screen, which runs the checks, writes
 * `preview-checks/result.json`, renames the request and logs
 * `[PREVIEW-CHECKS] finished`.
 *
 * Request fields (all optional): `renderer` (see below); `only`, the step
 * names to run (e.g. `["live_audio_stall_resume"]`, all steps when unset);
 * `repeat`, how many times each step runs in a row (1 to 50, default 1), to
 * measure a flaky check.
 */

const DIR = 'preview-checks';

function baseDir(): string {
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  return `${base}/${DIR}`;
}

export async function previewChecksRequested(): Promise<boolean> {
  try {
    return await exists(`${baseDir()}/request.json`);
  } catch {
    return false;
  }
}

type CaseResult = { name: string; ok: boolean; [key: string]: unknown };

/**
 * The request's `renderer` (`'auto'`, `'compositor'` or `'platform'`), passed to
 * every preview the checks make; unset: the player's default (`'auto'`).
 */
let requestedRenderer: VideoPreviewRendererMode | undefined;

/** `createVideoPreviewPlayer` with the request's renderer. */
function createCheckPlayer(
  source: Parameters<typeof createVideoPreviewPlayer>[0],
  options?: VideoPreviewPlayerOptions
): Promise<VideoPreviewPlayer> {
  return createVideoPreviewPlayer(
    source,
    requestedRenderer ? { ...options, renderer: requestedRenderer } : options
  );
}

/** The renderer named in `request.json`, or undefined (any other value too). */
async function readRequestedRenderer(
  dir: string
): Promise<VideoPreviewRendererMode | undefined> {
  try {
    const raw = JSON.parse(await readFile(`${dir}/request.json`, 'utf8')) as {
      renderer?: unknown;
    };
    const r = raw?.renderer;
    return r === 'auto' || r === 'compositor' || r === 'platform'
      ? r
      : undefined;
  } catch {
    return undefined;
  }
}

/** The request's `only` (step names) and `repeat` (1 to 50, default 1). */
async function readRequestedSteps(
  dir: string
): Promise<{ only: string[] | null; repeat: number }> {
  try {
    const raw = JSON.parse(await readFile(`${dir}/request.json`, 'utf8')) as {
      only?: unknown;
      repeat?: unknown;
    };
    const only = Array.isArray(raw?.only)
      ? raw.only.filter((n): n is string => typeof n === 'string')
      : null;
    const n = typeof raw?.repeat === 'number' ? Math.floor(raw.repeat) : 1;
    return { only, repeat: Math.min(Math.max(n, 1), 50) };
  } catch {
    return { only: null, repeat: 1 };
  }
}

/** Mounts a `VideoPreviewView` for the player (null unmounts it). */
export type ShowPlayer = (player: VideoPreviewPlayer | null) => void;

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

/** Android emulators (not real devices): their mixer and decode threads stall under host load. */
function isEmulator(): boolean {
  if (Platform.OS !== 'android') return false;
  const c = Platform.constants as {
    Fingerprint?: string;
    Model?: string;
    Brand?: string;
  };
  const fp = (c.Fingerprint ?? '').toLowerCase();
  const model = (c.Model ?? '').toLowerCase();
  return (
    fp.includes('generic') ||
    fp.includes('emulator') ||
    model.includes('sdk_gphone') ||
    model.includes('emulator')
  );
}

/** A gap between two 20 ms timer ticks above this means the app was starved of CPU. */
const LOAD_GAP_MS = 120;
/** A fixed busy loop taking this many times its quickest run means the CPU is shared. */
const LOAD_SLOWDOWN = 2.5;
/** Attempts of a timing check on an emulator that failed under load. */
const LOAD_ATTEMPTS = 3;

/** Median of the fixed busy loop on a quiet emulator host, from calibration runs. */
const CPU_PROBE_QUIET_MS = 22;
let lastProbes: number[] = [];

/** Duration of a fixed busy loop. */
function cpuProbeMs(): number {
  const t0 = Date.now();
  let x = 0;
  for (let i = 0; i < 1_500_000; i++) x += Math.sqrt(i);
  return Date.now() - t0 + (x < 0 ? 1 : 0);
}

/** Median slowdown of the busy loop against its quiet duration, over a few runs. */
async function cpuSlowdown(): Promise<number> {
  const runs: number[] = [];
  for (let i = 0; i < 5; i++) {
    runs.push(cpuProbeMs());
    await sleep(20);
  }
  lastProbes = runs;
  runs.sort((a, b) => a - b);
  return runs[2]! / CPU_PROBE_QUIET_MS;
}

/**
 * Timing checks (underruns, stalls, dropped frames) can fail on an emulator only
 * because the host starves it (audio mixer stalls, frames late). On a real device
 * and on the simulator the check runs once with strict thresholds. On an emulator
 * a failed attempt counts as load only when the app was starved during it or right
 * after it: a 20 ms timer ticker saw a gap above `LOAD_GAP_MS`, or a fixed busy
 * loop ran `LOAD_SLOWDOWN` times slower than its quiet duration. It then runs again,
 * up to `LOAD_ATTEMPTS` attempts. A failure on a quiet emulator fails at once, and
 * a real bug fails every attempt. All attempts failing under load marks the case
 * `inconclusive: 'load'` (`ok` is false, the log says INCONCLUSIVE and the summary
 * counts it apart from FAIL), never a silent pass.
 */
async function loadGuarded(
  run: () => Promise<CaseResult>
): Promise<CaseResult> {
  if (!isEmulator()) return run();
  const attempts: Array<{
    ok: boolean;
    maxGapMs: number;
    stalls: number;
    slowdown: number;
    probes: number[];
  }> = [];
  let last: CaseResult | null = null;
  for (let i = 0; i < LOAD_ATTEMPTS; i++) {
    await cpuSlowdown();
    let prev = Date.now();
    let maxGapMs = 0;
    let stalls = 0;
    const tick = setInterval(() => {
      const now = Date.now();
      const gap = now - prev - 20;
      prev = now;
      if (gap > maxGapMs) maxGapMs = gap;
      if (gap > LOAD_GAP_MS) stalls++;
    }, 20);
    try {
      last = await run();
    } finally {
      clearInterval(tick);
    }
    const slowdown = await cpuSlowdown();
    attempts.push({
      ok: last.ok,
      maxGapMs,
      stalls,
      slowdown,
      probes: lastProbes,
    });
    if (last.ok) {
      return attempts.length > 1
        ? { ...last, retriedUnderLoad: attempts.length - 1, attempts }
        : { ...last, attempts };
    }
    if (stalls === 0 && slowdown < LOAD_SLOWDOWN) return { ...last, attempts };
  }
  return { ...last!, ok: false, inconclusive: 'load', attempts };
}

/** One frame of the bundled clip (30 fps), µs. */
const FRAME_US = 1_000_000 / 30;

function waitEvent<T extends VideoPreviewEventType>(
  player: VideoPreviewPlayer,
  type: T,
  timeoutMs: number
): { promise: Promise<VideoPreviewEventOf<T> | null>; off: () => void } {
  let off: () => void = () => undefined;
  const promise = new Promise<VideoPreviewEventOf<T> | null>((resolve) => {
    const timer = setTimeout(() => {
      off();
      resolve(null);
    }, timeoutMs);
    off = player.addListener(type, (e) => {
      clearTimeout(timer);
      off();
      resolve(e);
    });
  });
  return { promise, off: () => off() };
}

function seekShape(r: VideoPreviewSeekResult): boolean {
  const keys = Object.keys(r).sort().join(',');
  return (
    keys === 'actualUs,requestedUs,status' &&
    typeof r.status === 'string' &&
    Number.isFinite(r.requestedUs) &&
    Number.isFinite(r.actualUs)
  );
}

async function clipChecks(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult[]> {
  const out: CaseResult[] = [];
  const buffer = await createOfflineVideoBufferFromFile(clip);
  const player = await createCheckPlayer(buffer, {
    startAtUs: 1_500_000,
  });
  try {
    const first = waitEvent(player, 'firstFrameRendered', 10000);
    show(player);
    const ev = await first.promise;
    const snap = await player.getStatus();
    out.push({
      name: 'clip_startAtUs_1500000',
      ok:
        player.initialStatus.positionUs >= 1_500_000 &&
        ev != null &&
        ev.positionUs >= 1_500_000 &&
        snap.positionUs >= 1_500_000,
      initialPositionUs: player.initialStatus.positionUs,
      firstFramePositionUs: ev?.positionUs ?? null,
      positionUsAfterFirstFrame: snap.positionUs,
    });

    const before = (await player.getStatus()).positionUs;
    const step = await player.stepFrame(1);
    const step2 = await player.stepFrame(-1);
    out.push({
      name: 'stepFrame_result',
      ok:
        seekShape(step) &&
        seekShape(step2) &&
        step.actualUs > before &&
        step2.actualUs < step.actualUs,
      positionBeforeUs: before,
      forward: step,
      back: step2,
    });

    await player.seekTo(1_000_000);
    await sleep(300);
    const at = (await player.getStatus()).positionUs;
    const by = await player.seekBy(500_000);
    const byBack = await player.seekBy(-300_000);
    out.push({
      name: 'seekBy_result',
      ok:
        seekShape(by) &&
        seekShape(byBack) &&
        by.requestedUs === at + 500_000 &&
        byBack.requestedUs === by.actualUs - 300_000,
      positionBeforeUs: at,
      plus500000: by,
      minus300000: byBack,
    });

    // Outside the clip: clamped to its ends, with the request kept.
    const before0 = await player.seekTo(-500_000);
    const pastEnd = await player.seekTo(60_000_000);
    out.push({
      name: 'seek_clamped',
      ok:
        before0.status === 'clamped' &&
        before0.requestedUs === -500_000 &&
        before0.actualUs === 0 &&
        pastEnd.status === 'clamped' &&
        pastEnd.requestedUs === 60_000_000 &&
        pastEnd.actualUs > 7_900_000 &&
        pastEnd.actualUs <= 8_000_000,
      beforeStart: before0,
      pastEnd,
    });

    // Two seeks, the second sent before the first one's frame is shown
    // (decoding from the keyframe at 1 s up to 1.9 s takes a while).
    await player.seekTo(500_000);
    const firstSeek = player.seekTo(1_900_000);
    const secondSeek = player.seekTo(2_900_000);
    const [r1, r2] = await Promise.all([firstSeek, secondSeek]);
    out.push({
      name: 'seek_superseded',
      ok:
        r1.status === 'superseded' &&
        r1.requestedUs === 1_900_000 &&
        r2.status === 'completed' &&
        r2.requestedUs === 2_900_000 &&
        Math.abs(r2.actualUs - 2_900_000) <= FRAME_US / 2,
      first: r1,
      second: r2,
    });

    // seekCompleted carries the request, not the frame shown.
    const completed = waitEvent(player, 'seekCompleted', 5000);
    const between = await player.seekTo(2_010_000);
    const ev2 = await completed.promise;
    // One microsecond value on both platforms: frame 46 at 30 fps.
    await player.seekTo(1_500_000);
    const exact = await player.stepFrame(1);
    const snapExact = await player.getStatus();
    out.push({
      name: 'seek_values_exact',
      ok:
        between.status === 'completed' &&
        between.requestedUs === 2_010_000 &&
        between.actualUs === 2_000_000 &&
        ev2 != null &&
        ev2.result.requestedUs === 2_010_000 &&
        ev2.result.actualUs === 2_000_000 &&
        exact.requestedUs === 1_533_333 &&
        exact.actualUs === 1_533_333 &&
        snapExact.positionUs === 1_533_333,
      between,
      seekCompleted: ev2,
      stepTo46: exact,
      positionAfterStepUs: snapExact.positionUs,
    });
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await releasePipelineVideoBuffer(buffer);
  }
  return out;
}

async function liveEdgeUs(bufferId: string): Promise<number> {
  const info = (await getPipelineVideoBufferInfo(bufferId)) as {
    liveEdgeUs?: number;
  };
  return info.liveEdgeUs ?? -1;
}

async function liveStartChecks(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult[]> {
  const out: CaseResult[] = [];
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  try {
    // The clip goes in at once; the buffer keeps recording until finalize.
    await ingestFileToLiveVideoBuffer(clip, live, { pacing: 'asFast' });
    const edgeAtCreateUs = await liveEdgeUs(live.bufferId);
    const atEdge = await createCheckPlayer(live, {
      audio: { source: 'none' },
      live: { startAt: 'liveEdge', targetLatencyMs: 500 },
    });
    const oldest = await createCheckPlayer(live, {
      audio: { source: 'none' },
      live: { startAt: 'oldest' },
    });
    const e = atEdge.initialStatus;
    const o = oldest.initialStatus;
    const toEdge = await oldest.seekToLiveEdge();
    const afterEdge = await oldest.getStatus();
    await oldest.destroy();
    out.push({
      name: 'seekToLiveEdge_result',
      ok:
        seekShape(toEdge) &&
        Math.abs(toEdge.requestedUs - edgeAtCreateUs) <= 1000 &&
        Math.abs(toEdge.actualUs - (edgeAtCreateUs - 1_000_000)) <= 1000 &&
        afterEdge.atLiveEdge === true,
      result: toEdge,
      atLiveEdgeAfter: afterEdge.atLiveEdge,
    });
    out.push({
      name: 'live_startAt',
      ok:
        e.atLiveEdge === true &&
        Math.abs(e.positionUs - (edgeAtCreateUs - 500_000)) <= 120_000 &&
        o.atLiveEdge === false &&
        o.positionUs === o.seekableRange.startUs,
      edgeAtCreateUs,
      liveEdge: {
        positionUs: e.positionUs,
        liveEdgeUs: e.liveEdgeUs,
        atLiveEdge: e.atLiveEdge,
      },
      oldest: {
        positionUs: o.positionUs,
        seekableStartUs: o.seekableRange.startUs,
        atLiveEdge: o.atLiveEdge,
      },
    });

    // Following the edge of a buffer that still records: it plays into the
    // newest packet, holds there (buffering) instead of running past it and
    // does not end; finalize ends it.
    const states = new Set<string>();
    const offStates = atEdge.addListener('stateChanged', (ev) =>
      states.add(ev.state)
    );
    show(atEdge);
    await sleep(800);
    await atEdge.play();
    const samples: unknown[] = [];
    let maxPastEdgeUs = -Infinity;
    for (let i = 0; i < 6; i++) {
      await sleep(500);
      const s = await atEdge.getStatus();
      // The buffer's own edge, read after the snapshot (the snapshot's is up
      // to 100 ms old).
      const edgeUs = await liveEdgeUs(live.bufferId);
      maxPastEdgeUs = Math.max(maxPastEdgeUs, s.positionUs - edgeUs);
      samples.push({
        state: s.state,
        positionUs: s.positionUs,
        edgeUs,
        atLiveEdge: s.atLiveEdge,
        framesRendered: s.stats.framesRendered,
      });
    }
    const last = await atEdge.getStatus();
    const edgeBeforeFinishUs = await liveEdgeUs(live.bufferId);
    const ended = waitEvent(atEdge, 'ended', 15000);
    await finalizeLiveVideoBuffer(live);
    const endEv = await ended.promise;
    const fin = await atEdge.getStatus();
    offStates();
    out.push({
      name: 'live_follow_then_finish',
      ok:
        (last.state === 'playing' || last.state === 'buffering') &&
        last.liveEdgeUs != null &&
        last.positionUs >= e.positionUs + 400_000 &&
        last.stats.framesRendered > 0 &&
        endEv != null &&
        fin.durationUs != null,
      samples,
      ended: endEv != null,
      afterFinish: {
        state: fin.state,
        positionUs: fin.positionUs,
        durationUs: fin.durationUs,
      },
    });
    out.push({
      name: 'live_edge_never_passed',
      ok:
        maxPastEdgeUs <= FRAME_US + 1000 &&
        states.has('buffering') &&
        last.state === 'buffering' &&
        last.positionUs <= edgeBeforeFinishUs + FRAME_US,
      maxPastEdgeUs,
      statesSeen: [...states],
      lastState: last.state,
      lastPositionUs: last.positionUs,
      edgeUs: edgeBeforeFinishUs,
    });
    show(null);
    await sleep(200);
    await atEdge.destroy();
  } finally {
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
  return out;
}

async function liveResyncCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // The preview follows an empty recording buffer, then the producer delivers
  // the whole clip at once: the edge is far ahead of the playhead.
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  const player = await createCheckPlayer(live, {
    audio: { source: 'none' },
    live: { startAt: 'liveEdge', targetLatencyMs: 500, maxLatencyMs: 1500 },
  });
  try {
    const resync = waitEvent(player, 'liveEdgeResynced', 10000);
    await player.play();
    await ingestFileToLiveVideoBuffer(clip, live, { pacing: 'asFast' });
    const edgeUs = await liveEdgeUs(live.bufferId);
    show(player);
    const ev = await resync.promise;
    await sleep(1000);
    const after = await player.getStatus();
    show(null);
    await sleep(200);
    return {
      name: 'live_resync',
      ok:
        ev != null &&
        ev.lagMs > 1500 &&
        Math.abs(ev.newUs - (edgeUs - 500_000)) <= 120_000 &&
        after.atLiveEdge === true,
      edgeUs,
      event: ev,
      after: {
        state: after.state,
        positionUs: after.positionUs,
        liveEdgeUs: after.liveEdgeUs,
        atLiveEdge: after.atLiveEdge,
      },
    };
  } finally {
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
}

async function liveGrowingCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // Packets arrive while the preview plays: a realtime ingest into a buffer
  // the preview follows from the start. The ingest runs on a native worker,
  // so the preview's snapshot and the buffer's edge are read while it runs.
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  const player = await createCheckPlayer(live, {
    audio: { source: 'none' },
  });
  const progress: Array<{ positionUs: number; liveEdgeUs: number | null }> = [];
  let resyncs = 0;
  let endedBeforeFinish = false;
  const offs = [
    player.addListener('progress', (e) =>
      progress.push({ positionUs: e.positionUs, liveEdgeUs: e.liveEdgeUs })
    ),
    player.addListener('liveEdgeResynced', () => {
      resyncs += 1;
    }),
    player.addListener('ended', () => {
      endedBeforeFinish = true;
    }),
  ];
  try {
    await player.play();
    let ingestDone = false;
    const ingest = ingestFileToLiveVideoBuffer(clip, live, {
      pacing: 'realtime',
    }).finally(() => {
      ingestDone = true;
    });
    setTimeout(() => show(player), 300);
    let maxPastEdgeUs = -Infinity;
    let samples = 0;
    while (!ingestDone) {
      await sleep(400);
      const s = await player.getStatus();
      const edgeUs = await liveEdgeUs(live.bufferId);
      maxPastEdgeUs = Math.max(maxPastEdgeUs, s.positionUs - edgeUs);
      samples += 1;
    }
    await ingest;
    const snap = await player.getStatus();
    const lastProgress = progress[progress.length - 1];
    show(null);
    await sleep(200);
    return {
      name: 'live_growing_follow',
      ok:
        !endedBeforeFinish &&
        resyncs === 0 &&
        progress.length >= 10 &&
        lastProgress != null &&
        lastProgress.positionUs > 6_000_000 &&
        (lastProgress.liveEdgeUs ?? 0) > 7_000_000 &&
        (snap.state === 'playing' || snap.state === 'buffering') &&
        snap.stats.framesRendered > 100 &&
        samples >= 10 &&
        maxPastEdgeUs <= FRAME_US + 1000,
      snapshotsDuringIngest: samples,
      maxPastEdgeUs,
      progressEvents: progress.length,
      firstProgress: progress[0] ?? null,
      lastProgress: lastProgress ?? null,
      resyncs,
      endedBeforeFinish,
      afterIngest: {
        state: snap.state,
        positionUs: snap.positionUs,
        liveEdgeUs: snap.liveEdgeUs,
        framesRendered: snap.stats.framesRendered,
        framesDropped: snap.stats.framesDropped,
        renderer: snap.stats.renderer,
      },
    };
  } finally {
    for (const off of offs) off();
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
}

async function ingestWhileLiveChecks(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult[]> {
  // A realtime ingest runs (8 s): the module answers meanwhile, a preview
  // WITH the clip's sound follows the growing buffer, and a finalize stops
  // the ingest.
  const out: CaseResult[] = [];
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  let player: VideoPreviewPlayer | null = null;
  let ingestDoneAt = 0;
  let ingestError: string | null = null;
  let ingestState: string | null = null;
  try {
    const ingest = ingestFileToLiveVideoBuffer(clip, live, {
      pacing: 'realtime',
    })
      .then((info) => {
        ingestState = info.state;
      })
      .catch((e) => {
        ingestError = String(e);
      })
      .finally(() => {
        ingestDoneAt = Date.now();
      });
    await sleep(800);
    const t0 = Date.now();
    const during = await getPipelineVideoBufferInfo(live.bufferId);
    const infoMs = Date.now() - t0;
    const t1 = Date.now();
    player = await createCheckPlayer(live, {
      live: { startAt: 'liveEdge', targetLatencyMs: 500 },
    });
    const createMs = Date.now() - t1;
    out.push({
      name: 'ingest_does_not_block',
      ok:
        infoMs < 1000 &&
        createMs < 1500 &&
        ingestDoneAt === 0 &&
        during.frameCount < 240,
      infoMs,
      createMs,
      framesDuringIngest: during.frameCount,
      ingestStillRunning: ingestDoneAt === 0,
    });

    const p = player;
    show(p);
    await sleep(500);
    await p.play();
    const samples: Array<Record<string, unknown>> = [];
    let maxPastEdgeUs = -Infinity;
    for (let i = 0; i < 8; i++) {
      await sleep(300);
      const s = await p.getStatus();
      const edgeUs = await liveEdgeUs(live.bufferId);
      maxPastEdgeUs = Math.max(maxPastEdgeUs, s.positionUs - edgeUs);
      samples.push({
        state: s.state,
        positionUs: s.positionUs,
        edgeUs,
        audio: s.audio.status,
        framesRendered: s.stats.framesRendered,
      });
    }
    const firstS = samples[0]!;
    const lastS = samples[samples.length - 1]!;
    out.push({
      name: 'live_audio_follow',
      ok:
        p.initialStatus.audio.status === 'playing' &&
        lastS.audio === 'playing' &&
        (lastS.state === 'playing' || lastS.state === 'buffering') &&
        (lastS.positionUs as number) >
          (firstS.positionUs as number) + 1_200_000 &&
        (lastS.framesRendered as number) > 30 &&
        maxPastEdgeUs <= FRAME_US + 1000 &&
        ingestDoneAt === 0,
      initialAudio: p.initialStatus.audio,
      maxPastEdgeUs,
      samples,
    });

    // The documented way to stop an ingest: finalize while it runs.
    const f0 = Date.now();
    const fin = await finalizeLiveVideoBuffer(live);
    await ingest;
    out.push({
      name: 'finalize_stops_ingest',
      ok:
        ingestError == null &&
        ingestDoneAt > 0 &&
        ingestDoneAt - f0 < 1500 &&
        ingestState === 'finished' &&
        fin.info.state === 'finished' &&
        fin.info.frameCount < 240,
      stoppedAfterMs: ingestDoneAt - f0,
      ingestError,
      ingestState,
      framesKept: fin.info.frameCount,
    });
  } finally {
    show(null);
    await sleep(200);
    await player?.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
  return out;
}

async function audioEdgeChecks(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult[]> {
  // With the clip's sound (the default): the hold at a stalled edge, and a
  // preview 50 ms behind a realtime producer: never past the edge, holding
  // and playing on with its sound when it reaches it.
  const out: CaseResult[] = [];
  const sample = async (
    p: VideoPreviewPlayer,
    bufferId: string,
    n: number,
    everyMs: number
  ) => {
    let maxPastEdgeUs = -Infinity;
    const rows: Array<Record<string, unknown>> = [];
    for (let i = 0; i < n; i++) {
      await sleep(everyMs);
      const s = await p.getStatus();
      const edgeUs = await liveEdgeUs(bufferId);
      maxPastEdgeUs = Math.max(maxPastEdgeUs, s.positionUs - edgeUs);
      rows.push({
        state: s.state,
        positionUs: s.positionUs,
        edgeUs,
        audio: s.audio.status,
      });
    }
    return { maxPastEdgeUs, rows };
  };

  const stalled = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  await ingestFileToLiveVideoBuffer(clip, stalled, { pacing: 'asFast' });
  const p1 = await createCheckPlayer(stalled, {
    live: { startAt: 'liveEdge', targetLatencyMs: 500 },
  });
  try {
    const states = new Set<string>();
    const off = p1.addListener('stateChanged', (e) => states.add(e.state));
    show(p1);
    await sleep(600);
    await p1.play();
    const r = await sample(p1, stalled.bufferId, 8, 300);
    off();
    const lastRow = r.rows[r.rows.length - 1]!;
    out.push({
      name: 'live_audio_edge_hold',
      ok:
        p1.initialStatus.audio.status === 'playing' &&
        states.has('buffering') &&
        lastRow.state === 'buffering' &&
        r.maxPastEdgeUs <= FRAME_US + 1000,
      maxPastEdgeUs: r.maxPastEdgeUs,
      statesSeen: [...states],
      last: lastRow,
    });
  } finally {
    show(null);
    await sleep(200);
    await p1.destroy();
    await finalizeLiveVideoBuffer(stalled).catch(() => undefined);
    await releasePipelineVideoBuffer(stalled).catch(() => undefined);
  }

  const growing = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  const ingest = ingestFileToLiveVideoBuffer(clip, growing, {
    pacing: 'realtime',
  });
  await sleep(500);
  const p2 = await createCheckPlayer(growing, {
    live: { startAt: 'liveEdge', targetLatencyMs: 50 },
  });
  try {
    const states: string[] = [];
    const off = p2.addListener('stateChanged', (e) => states.push(e.state));
    show(p2);
    await sleep(400);
    await p2.play();
    const r = await sample(p2, growing.bufferId, 12, 250);
    off();
    const firstBuffering = states.indexOf('buffering');
    const playedOn =
      firstBuffering >= 0 && states.slice(firstBuffering).includes('playing');
    const first = r.rows[0]!;
    const lastRow = r.rows[r.rows.length - 1]!;
    out.push({
      // A clock that follows the sound output (Android) stays behind the
      // edge by the output's buffer and need not hold; one that does not
      // (iOS) reaches the edge, holds and plays on. Either way: never past
      // the edge, playing with sound.
      name: 'live_audio_rebuffer',
      ok:
        (playedOn || !states.includes('buffering')) &&
        r.maxPastEdgeUs <= FRAME_US + 1000 &&
        (lastRow.positionUs as number) - (first.positionUs as number) >
          1_000_000 &&
        lastRow.audio === 'playing',
      maxPastEdgeUs: r.maxPastEdgeUs,
      states,
      heldAndPlayedOn: playedOn,
      first,
      last: lastRow,
    });
  } finally {
    show(null);
    await sleep(200);
    await p2.destroy();
    await finalizeLiveVideoBuffer(growing).catch(() => undefined);
    await ingest.catch(() => undefined);
    await releasePipelineVideoBuffer(growing).catch(() => undefined);
  }
  return out;
}

async function evictionCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // A 2 s ring without spool: a paused preview at the oldest frame is
  // overtaken by a realtime producer and moves to what the ring still holds.
  // (The view attaches after the producer started: a renderer made before
  // the buffer has its codec config cannot show it, a separate issue.)
  const live = await createEmptyLiveVideoBuffer({
    ringMs: 2_000,
    retention: 'none',
  });
  const ingest = ingestFileToLiveVideoBuffer(clip, live, {
    pacing: 'realtime',
  });
  await sleep(500);
  const player = await createCheckPlayer(live, {
    audio: { source: 'none' },
    live: { startAt: 'oldest' },
  });
  try {
    const events: Array<{ previousUs: number; newUs: number }> = [];
    const off = player.addListener('positionEvicted', (e) =>
      events.push({ previousUs: e.previousUs, newUs: e.newUs })
    );
    show(player);
    await ingest;
    await sleep(1500);
    off();
    const snap = await player.getStatus();
    const info = (await getPipelineVideoBufferInfo(live.bufferId)) as {
      seekableStartUs?: number;
      ringEvictedFrames?: number;
    };
    const startUs = info.seekableStartUs ?? 0;
    const ev = events[0] ?? null;
    return {
      name: 'position_evicted',
      ok:
        ev != null &&
        ev.previousUs < 1_000_000 &&
        ev.newUs > ev.previousUs &&
        startUs >= 4_000_000 &&
        snap.state === 'paused' &&
        snap.positionUs >= startUs &&
        snap.seekableRange.startUs === startUs,
      events,
      ringEvictedFrames: info.ringEvictedFrames ?? null,
      after: {
        state: snap.state,
        positionUs: snap.positionUs,
        seekableRange: snap.seekableRange,
      },
      bufferSeekableStartUs: startUs,
    };
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
}

async function noAudioPacingCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // A live preview without sound plays from the oldest frame of a buffer that
  // holds the whole clip: the picture keeps to the clock (frames handed to the
  // display about as fast as the position moves), it does not race ahead.
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  await ingestFileToLiveVideoBuffer(clip, live, { pacing: 'asFast' });
  const player = await createCheckPlayer(live, {
    audio: { source: 'none' },
    live: { startAt: 'oldest' },
  });
  try {
    const first = waitEvent(player, 'firstFrameRendered', 8000);
    show(player);
    await first.promise;
    await sleep(300);
    const start = await player.getStatus();
    await player.play();
    await sleep(1500);
    const s = await player.getStatus();
    const playedFrames = (s.positionUs - start.positionUs) / FRAME_US;
    const handedFrames = s.stats.framesRendered - start.stats.framesRendered;
    return {
      name: 'live_no_audio_paced',
      ok:
        s.state === 'playing' &&
        s.positionUs - start.positionUs > 1_000_000 &&
        handedFrames <= playedFrames + 20,
      playedUs: s.positionUs - start.positionUs,
      playedFrames,
      handedFrames,
      totalFrames: 240,
    };
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
}

async function attachBeforeConfigCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // The view attaches to an empty recording buffer: it has no codec config
  // yet. The renderer waits for it and shows the first frame once the
  // producer's first packets arrive, without an error.
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  const player = await createCheckPlayer(live, {
    audio: { source: 'none' },
    live: { startAt: 'oldest' },
  });
  const errors: string[] = [];
  const offErr = player.addListener('error', (e) =>
    errors.push(`${e.code}: ${e.message}`)
  );
  try {
    show(player);
    await sleep(800);
    const before = await player.getStatus();
    const first = waitEvent(player, 'firstFrameRendered', 8000);
    await ingestFileToLiveVideoBuffer(clip, live, { pacing: 'asFast' });
    const ev = await first.promise;
    await sleep(300);
    const shown = await player.getStatus();
    await player.play();
    await sleep(1000);
    const played = await player.getStatus();
    await player.pause();
    const seek = await Promise.race([
      player.seekTo(4_000_000),
      sleep(5000).then(() => null),
    ]);
    return {
      name: 'attach_before_codec_config',
      ok:
        errors.length === 0 &&
        ev != null &&
        shown.videoAttached &&
        shown.stats.framesRendered > 0 &&
        played.positionUs > shown.positionUs + 500_000 &&
        played.stats.framesRendered > shown.stats.framesRendered &&
        seek != null &&
        seek.status === 'completed',
      errors,
      beforeConfig: {
        state: before.state,
        videoAttached: before.videoAttached,
        framesRendered: before.stats.framesRendered,
      },
      firstFrame: ev,
      shown: {
        state: shown.state,
        videoAttached: shown.videoAttached,
        framesRendered: shown.stats.framesRendered,
      },
      played: {
        state: played.state,
        positionUs: played.positionUs,
        framesRendered: played.stats.framesRendered,
      },
      seek,
    };
  } finally {
    offErr();
    show(null);
    await sleep(200);
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
}

type Sample = { t: number; state: string; positionUs: number; edgeUs: number };
type StateAt = { t: number; state: string; positionUs: number };

/**
 * The media time advanced per wall time after the first hold at or past
 * `fromUs`: from the first sample 300 ms after it played on (past the sound
 * output's restart) to the last sample.
 */
function rateAfterHold(states: StateAt[], samples: Sample[], fromUs = 0) {
  const held = states.findIndex(
    (s) => s.state === 'buffering' && s.positionUs >= fromUs
  );
  const resumed =
    held >= 0
      ? states.slice(held).find((s) => s.state === 'playing') ?? null
      : null;
  const from =
    resumed != null
      ? samples.find((r) => r.t >= resumed.t + 300 && r.state === 'playing')
      : undefined;
  const last = samples[samples.length - 1] ?? null;
  if (from == null || last == null || last.t <= from.t + 500) {
    return { resumed, rate: null };
  }
  return {
    resumed,
    // Media ms per wall ms (positions are µs).
    rate: (last.positionUs - from.positionUs) / 1000 / (last.t - from.t),
  };
}

async function catchUpCheck(show: ShowPlayer): Promise<CaseResult> {
  // A realtime producer of a clip with B-frames. The preview plays before the
  // producer starts, so it holds at the empty edge first; the producer
  // delivers in real time (the ingest takes the clip's 5 s), so after that
  // hold the preview plays on at the speed of real time.
  const clip = fileSourceFromBundledPath(TEST_VIDEO_CODEC_FILES.h264_720p_5s_b);
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  const player = await createCheckPlayer(live, {
    audio: { source: 'none' },
    live: { startAt: 'liveEdge', targetLatencyMs: 50 },
  });
  const states: StateAt[] = [];
  const off = player.addListener('stateChanged', (e) =>
    states.push({ t: Date.now(), state: e.state, positionUs: e.positionUs })
  );
  show(player);
  await sleep(300);
  await player.play();
  await sleep(200);
  const t0 = Date.now();
  let ingestMs = -1;
  const ingest = ingestFileToLiveVideoBuffer(clip, live, {
    pacing: 'realtime',
  }).then(() => {
    ingestMs = Date.now() - t0;
  });
  const samples: Sample[] = [];
  try {
    while (ingestMs < 0 && Date.now() - t0 < 12000) {
      await sleep(100);
      const s = await player.getStatus();
      const edgeUs = await liveEdgeUs(live.bufferId);
      samples.push({
        t: Date.now(),
        state: s.state,
        positionUs: s.positionUs,
        edgeUs,
      });
    }
    await ingest;
    const { resumed, rate } = rateAfterHold(states, samples);
    const holds = states.filter((s) => s.state === 'buffering').length;
    const first = samples[0] ?? null;
    const last = samples[samples.length - 1] ?? null;
    const producerRate =
      first && last && last.t > first.t
        ? (last.edgeUs - first.edgeUs) / 1000 / (last.t - first.t)
        : null;
    return {
      name: 'catchup_after_hold',
      ok:
        ingestMs > 0 &&
        ingestMs < 5800 &&
        rate != null &&
        rate >= 0.85 &&
        rate <= 1.15,
      ingestMs,
      producerRate,
      rateAfterHold: rate,
      holds,
      resumedAt: resumed,
      lastSample: last,
      samples: samples.length,
    };
  } finally {
    off();
    show(null);
    await sleep(200);
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
}

async function audioStallResumeCheck(show: ShowPlayer): Promise<CaseResult> {
  // WITH sound: a realtime producer whose picture stalls for 1 s at 2 s (the
  // frame there lasts 1 s, timestamps go on). The preview 50 ms behind holds
  // at the newest frame, plays on with its sound when the next one arrives,
  // and keeps the speed of real time afterwards.
  const clip = fileSourceFromBundledPath(
    TEST_VIDEO_FILES.PREVIEW_STALL_H264_AAC
  );
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  const ingest = ingestFileToLiveVideoBuffer(clip, live, {
    pacing: 'realtime',
  });
  await sleep(400);
  const player = await createCheckPlayer(live, {
    live: { startAt: 'liveEdge', targetLatencyMs: 50 },
  });
  const states: StateAt[] = [];
  const off = player.addListener('stateChanged', (e) =>
    states.push({ t: Date.now(), state: e.state, positionUs: e.positionUs })
  );
  const samples: Sample[] = [];
  try {
    show(player);
    await sleep(300);
    await player.play();
    let maxPastEdgeUs = -Infinity;
    let audioAtEnd = '';
    for (let i = 0; i < 30; i++) {
      await sleep(150);
      const s = await player.getStatus();
      const edgeUs = await liveEdgeUs(live.bufferId);
      maxPastEdgeUs = Math.max(maxPastEdgeUs, s.positionUs - edgeUs);
      audioAtEnd = s.audio.status;
      samples.push({
        t: Date.now(),
        state: s.state,
        positionUs: s.positionUs,
        edgeUs,
      });
    }
    // The hold at the stall (one right at the start may come first).
    const held =
      states.find(
        (s) => s.state === 'buffering' && s.positionUs >= 1_900_000
      ) ?? null;
    const { resumed, rate } = rateAfterHold(states, samples, 1_900_000);
    const last = samples[samples.length - 1]!;
    return {
      name: 'live_audio_stall_resume',
      ok:
        player.initialStatus.audio.status === 'playing' &&
        held != null &&
        held.positionUs >= 1_900_000 &&
        held.positionUs <= 2_034_000 &&
        resumed != null &&
        last.positionUs > 3_200_000 &&
        rate != null &&
        rate >= 0.85 &&
        rate <= 1.15 &&
        maxPastEdgeUs <= FRAME_US + 1000 &&
        audioAtEnd === 'playing',
      initialAudio: player.initialStatus.audio.status,
      heldAt: held,
      resumedAt: resumed,
      rateAfterHold: rate,
      maxPastEdgeUs,
      audioAtEnd,
      states: states.map((s) => s.state),
      last,
      // position / edge / state every 150 ms, from the play
      rows: samples.map(
        (r) =>
          `${r.t - samples[0]!.t}:${Math.round(r.positionUs)}/${Math.round(
            r.edgeUs
          )}:${r.state}`
      ),
    };
  } finally {
    off();
    show(null);
    await sleep(200);
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await ingest.catch(() => undefined);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
}

async function underrunCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // Clean: play, pause, seek, play to the end; the output never runs dry.
  const buffer = await createOfflineVideoBufferFromFile(clip);
  const clean = await createCheckPlayer(buffer);
  let cleanUnderruns = -1;
  let cleanEnded = false;
  try {
    const first = waitEvent(clean, 'firstFrameRendered', 8000);
    show(clean);
    await first.promise;
    await clean.play();
    await sleep(1500);
    await clean.pause();
    await clean.seekTo(6_500_000);
    const ended = waitEvent(clean, 'ended', 6000);
    await clean.play();
    cleanEnded = (await ended.promise) != null;
    cleanUnderruns = (await clean.getStatus()).stats.audioUnderruns;
  } finally {
    show(null);
    await sleep(200);
    await clean.destroy();
    await releasePipelineVideoBuffer(buffer);
  }
  // Starved: a buffer that still records whose sound ends at 1.5 s while its
  // picture goes on to 4 s: the output runs dry while playing.
  const shortAudio = fileSourceFromBundledPath(
    TEST_VIDEO_FILES.PREVIEW_SHORTAUDIO_H264_AAC
  );
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  await ingestFileToLiveVideoBuffer(shortAudio, live, { pacing: 'asFast' });
  const starvedPlayer = await createCheckPlayer(live, {
    live: { startAt: 'oldest' },
  });
  try {
    const first = waitEvent(starvedPlayer, 'firstFrameRendered', 8000);
    show(starvedPlayer);
    await first.promise;
    await starvedPlayer.play();
    await sleep(3000);
    const s = await starvedPlayer.getStatus();
    return {
      name: 'audio_underruns',
      ok: cleanEnded && cleanUnderruns === 0 && s.stats.audioUnderruns >= 1,
      cleanEnded,
      cleanUnderruns,
      starvedUnderruns: s.stats.audioUnderruns,
      starved: {
        initialAudio: starvedPlayer.initialStatus.audio.status,
        state: s.state,
        positionUs: s.positionUs,
        audio: s.audio.status,
      },
    };
  } finally {
    show(null);
    await sleep(200);
    await starvedPlayer.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
}

async function liveImageOrderCheck(): Promise<CaseResult> {
  // Single-image ingests run on a native worker now: three ingests and a
  // finalize sent without waiting keep their order (frames 1, 2, 3, then
  // finished with 3), and the module answers meanwhile.
  const live = await createEmptyLiveImageBuffer({ ringFrames: 16 });
  const img = fileSourceFromBundledPath('test_images/sample.jpg');
  try {
    const sent = [
      ingestFileToLiveImageBuffer(img, live),
      ingestFileToLiveImageBuffer(img, live),
      ingestFileToLiveImageBuffer(img, live),
    ];
    const fin = finalizeLiveImageBuffer(live);
    const t0 = Date.now();
    const during = await getPipelineImageBufferInfo(live.bufferId).catch(
      () => null
    );
    const infoMs = Date.now() - t0;
    const counts = (await Promise.all(sent)).map((i) => i.frameCount);
    const finished = await fin;
    return {
      name: 'live_image_ingest_order',
      ok:
        counts.join(',') === '1,2,3' &&
        finished.info.state === 'finished' &&
        finished.info.frameCount === 3 &&
        during != null,
      counts,
      finished: {
        state: finished.info.state,
        frameCount: finished.info.frameCount,
      },
      infoMs,
    };
  } finally {
    await releasePipelineImageBuffer(live.bufferId).catch(() => undefined);
  }
}

async function keyframeSeekDropsCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // A keyframe seek shows a frame before its target while the clock stands at
  // the target: that frame is not late (iOS counts frames handed late).
  const buffer = await createOfflineVideoBufferFromFile(clip);
  const player = await createCheckPlayer(buffer, {
    audio: { source: 'none' },
  });
  try {
    const first = waitEvent(player, 'firstFrameRendered', 8000);
    show(player);
    await first.promise;
    const r1 = await player.seekTo(2_500_000, { mode: 'keyframe' });
    const r2 = await player.seekTo(5_600_000, { mode: 'keyframe' });
    await player.play();
    await sleep(700);
    const s = await player.getStatus();
    return {
      name: 'keyframe_seek_no_drops',
      ok:
        r1.status === 'completed' &&
        r1.actualUs % 1_000_000 === 0 &&
        r2.status === 'completed' &&
        r2.actualUs % 1_000_000 === 0 &&
        s.stats.framesDropped === 0 &&
        s.stats.framesRendered > 5,
      first: r1,
      second: r2,
      stats: s.stats,
    };
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await releasePipelineVideoBuffer(buffer);
  }
}

async function playPauseIdempotentCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // play() on a playing preview and pause() on a paused one resolve without
  // an error and leave the state as it was.
  const buffer = await createOfflineVideoBufferFromFile(clip);
  const player = await createCheckPlayer(buffer);
  const errors: string[] = [];
  const call = async (label: string, f: () => Promise<void>) => {
    try {
      await f();
    } catch (e) {
      errors.push(`${label}: ${String(e)}`);
    }
  };
  try {
    const first = waitEvent(player, 'firstFrameRendered', 8000);
    show(player);
    await first.promise;
    const beforeState = (await player.getStatus()).state;
    await call('pause_idle', () => player.pause());
    const readyState = (await player.getStatus()).state;
    await call('play_1', () => player.play());
    await call('play_2', () => player.play());
    await sleep(300);
    const playing = await player.getStatus();
    await call('pause_1', () => player.pause());
    await call('pause_2', () => player.pause());
    const paused = await player.getStatus();
    await sleep(200);
    const stillPaused = await player.getStatus();
    return {
      name: 'play_pause_idempotent',
      ok:
        errors.length === 0 &&
        readyState === beforeState &&
        (beforeState === 'ready' || beforeState === 'paused') &&
        playing.state === 'playing' &&
        playing.positionUs > 0 &&
        paused.state === 'paused' &&
        stillPaused.state === 'paused' &&
        Math.abs(stillPaused.positionUs - paused.positionUs) <= FRAME_US * 2,
      errors,
      beforeState,
      readyState,
      playingState: playing.state,
      pausedState: paused.state,
      positionUs: [
        playing.positionUs,
        paused.positionUs,
        stillPaused.positionUs,
      ],
    };
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await releasePipelineVideoBuffer(buffer);
  }
}

async function resyncWithSoundCheck(show: ShowPlayer): Promise<CaseResult> {
  // WITH sound, a resync forced on purpose: a realtime producer whose picture
  // stalls 1 s at 2 s and whose last frame is the one at 3 s (the buffer keeps
  // recording). The preview 50 ms behind holds at 2 s, plays on when the 3 s
  // frame arrives, is then more than its maximum latency (500 ms) behind the
  // edge and goes back to it with its sound. Before the live-edge fix the
  // edge read 4 s after that frame (3 s + the 1 s gap) and the resync went to
  // 3950 ms, 917 ms past the real edge.
  const clip = fileSourceFromBundledPath(
    TEST_VIDEO_FILES.PREVIEW_GAPEND_H264_AAC
  );
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  const ingest = ingestFileToLiveVideoBuffer(clip, live, {
    pacing: 'realtime',
  });
  await sleep(400);
  const player = await createCheckPlayer(live, {
    live: { startAt: 'liveEdge', targetLatencyMs: 50, maxLatencyMs: 500 },
  });
  const resyncs: Array<{ lagMs: number; newUs: number; audio?: string }> = [];
  const offResync = player.addListener('liveEdgeResynced', (e) => {
    resyncs.push({ lagMs: e.lagMs, newUs: e.newUs });
  });
  const samples: Sample[] = [];
  try {
    show(player);
    await sleep(300);
    await player.play();
    let maxPastEdgeUs = -Infinity;
    let audioAfterResync = '';
    for (let i = 0; i < 30; i++) {
      await sleep(120);
      const s = await player.getStatus();
      const edgeUs = await liveEdgeUs(live.bufferId);
      maxPastEdgeUs = Math.max(maxPastEdgeUs, s.positionUs - edgeUs);
      if (resyncs.length > 0 && audioAfterResync === '') {
        audioAfterResync = s.audio.status;
      }
      samples.push({
        t: Date.now(),
        state: s.state,
        positionUs: s.positionUs,
        edgeUs,
      });
    }
    await ingest;
    const last = samples[samples.length - 1]!;
    const resync = resyncs[resyncs.length - 1] ?? null;
    return {
      name: 'live_resync_with_sound',
      ok:
        player.initialStatus.audio.status === 'playing' &&
        resync != null &&
        resync.newUs <= 3_000_000 + FRAME_US + 1000 &&
        audioAfterResync === 'playing' &&
        maxPastEdgeUs <= FRAME_US + 1000 &&
        last.positionUs >= 2_900_000 &&
        last.positionUs <= 3_000_000 + FRAME_US + 1000 &&
        last.edgeUs <= 3_000_000 + FRAME_US + 1000,
      initialAudio: player.initialStatus.audio.status,
      resyncs,
      audioAfterResync,
      maxPastEdgeUs,
      last,
      rows: samples.map(
        (r) =>
          `${r.t - samples[0]!.t}:${Math.round(r.positionUs)}/${Math.round(
            r.edgeUs
          )}:${r.state}`
      ),
    };
  } finally {
    offResync();
    show(null);
    await sleep(200);
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await ingest.catch(() => undefined);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
  }
}

function slot(
  info: Awaited<ReturnType<typeof getCodecInfo>>,
  resource: CodecResource
) {
  return info.slots.find((x) => x.resource === resource) ?? null;
}

async function decoderBusyCheck(
  clip: FileSource,
  show: ShowPlayer,
  showSecond: ShowPlayer
): Promise<CaseResult> {
  // Two views with the software display decoder and a budget of one slot:
  // the second view gets no decoder (VIDEO_PREVIEW_DECODER_BUSY), its play()
  // rejects with the code, and it attaches by itself once the first preview
  // is released.
  const before = await getCodecInfo();
  const prevSw = slot(before, 'swVideoDecode');
  await configureCodecs({ budgets: { swVideoDecode: 1 } });
  const buffer = await createOfflineVideoBufferFromFile(clip);
  const first = await createCheckPlayer(buffer, {
    decodePolicy: 'software',
    audio: { source: 'none' },
  });
  const second = await createCheckPlayer(buffer, {
    decodePolicy: 'software',
    audio: { source: 'none' },
  });
  let firstReleased = false;
  try {
    const firstShown = waitEvent(first, 'firstFrameRendered', 8000);
    show(first);
    const firstFrame = await firstShown.promise;
    const held = await getCodecInfo();
    showSecond(second);
    await sleep(800);
    const waiting = await second.getStatus();
    let playError: string | null = null;
    try {
      await second.play();
    } catch (e) {
      playError = (e as { code?: string }).code ?? String(e);
    }
    const afterReject = await second.getStatus();
    const secondShown = waitEvent(second, 'firstFrameRendered', 4000);
    await first.destroy();
    firstReleased = true;
    const t0 = Date.now();
    const secondFrame = await secondShown.promise;
    const attachMs = Date.now() - t0;
    const attached = await second.getStatus();
    let playAfter: string | null = 'ok';
    try {
      await second.play();
    } catch (e) {
      playAfter = (e as { code?: string }).code ?? String(e);
    }
    await sleep(600);
    const played = await second.getStatus();
    const swHeld = slot(held, 'swVideoDecode');
    return {
      name: 'display_decoder_busy',
      ok:
        firstFrame != null &&
        swHeld?.inUse === 1 &&
        waiting.videoAttached === false &&
        playError === 'VIDEO_PREVIEW_DECODER_BUSY' &&
        afterReject.state !== 'playing' &&
        secondFrame != null &&
        attachMs < 2000 &&
        attached.videoAttached === true &&
        playAfter === 'ok' &&
        played.state === 'playing' &&
        played.positionUs > 300_000 &&
        played.stats.framesRendered > 0,
      swSlot: swHeld,
      waiting: { videoAttached: waiting.videoAttached, state: waiting.state },
      playError,
      afterRejectState: afterReject.state,
      attachedAfterRelease: secondFrame != null,
      attachMs,
      playAfter,
      played: {
        state: played.state,
        positionUs: played.positionUs,
        framesRendered: played.stats.framesRendered,
      },
    };
  } finally {
    showSecond(null);
    show(null);
    await sleep(200);
    if (!firstReleased) await first.destroy().catch(() => undefined);
    await second.destroy().catch(() => undefined);
    await releasePipelineVideoBuffer(buffer).catch(() => undefined);
    await configureCodecs({
      budgets: { swVideoDecode: prevSw?.max ?? 1 },
    }).catch(() => undefined);
  }
}

async function playWithoutViewCheck(clip: FileSource): Promise<CaseResult> {
  // A preview with sound and no view: play() starts the sound (it needs no
  // display slot) and the position moves in real time. Before, nothing fed
  // the sound and the position stood at 0.
  const buffer = await createOfflineVideoBufferFromFile(clip);
  const player = await createCheckPlayer(buffer);
  try {
    await player.play();
    const t0 = Date.now();
    await sleep(1000);
    const s = await player.getStatus();
    const elapsed = Date.now() - t0;
    return {
      name: 'play_without_view',
      ok:
        player.initialStatus.audio.status === 'playing' &&
        s.state === 'playing' &&
        s.audio.status === 'playing' &&
        s.videoAttached === false &&
        // Red was 0; the output's start-up and a loaded device cost some.
        s.positionUs > 300_000 &&
        s.positionUs < (elapsed + 200) * 1000,
      state: s.state,
      audio: s.audio.status,
      positionUs: s.positionUs,
      elapsedMs: elapsed,
    };
  } finally {
    await player.destroy();
    await releasePipelineVideoBuffer(buffer).catch(() => undefined);
  }
}

/**
 * Exact seeks into the B-frame clip (decode order 30K 34 32 31 33 38 36 35 37
 * ...): mid-frame and near frame boundaries, inside the window a live seek is
 * not clamped to (edge minus the default target latency of 1 s). Frames 3, 37,
 * 61 and 70 are B-frames, presented before the reference frame decoded ahead
 * of them.
 */
const BFRAME_TARGETS_US = [
  101_000, 1_250_000, 2_017_000, 2_345_000, 3_001_000, 3_517_000, 3_950_000,
];
/**
 * The frame nearest to each target (frame N at N/30 s; 1 250 000 is the midpoint
 * of frames 37 and 38, the earlier one wins): the same on every platform and
 * display decoder.
 */
const BFRAME_EXPECTED_US = [
  100_000, 1_233_333, 2_033_333, 2_333_333, 3_000_000, 3_533_333, 3_933_333,
];
/**
 * seekTo(2 345 000) (frame 70, a B-frame), stepFrame(+1), stepFrame(+1),
 * stepFrame(-1), seekBy(-1 300 000): each starts from the frame the one before
 * landed on.
 */
const BFRAME_STEPS_US = [2_333_333, 2_366_667, 2_400_000, 2_366_667, 1_066_667];

const sameUs = (a: number[], b: number[]) =>
  a.length === b.length && a.every((ms, i) => ms === b[i]);

/**
 * An offline preview of the B-frame clip with the default display decoder
 * (the platform's hardware one) or the software one: its exact seeks land on
 * the nearest frame, and a step or a relative seek after one starts from that
 * frame. The seek result is the frame the renderer reports as shown first,
 * which is also the position and the time the clock starts from.
 */
async function bframeSeekCheck(
  show: ShowPlayer,
  software: boolean
): Promise<CaseResult> {
  const clip = fileSourceFromBundledPath(TEST_VIDEO_CODEC_FILES.h264_720p_5s_b);
  const buffer = await createOfflineVideoBufferFromFile(clip);
  const player = await createCheckPlayer(buffer, {
    audio: { source: 'none' },
    ...(software ? { decodePolicy: 'software' as const } : {}),
  });
  try {
    const first = waitEvent(player, 'firstFrameRendered', 10000);
    show(player);
    const firstFrame = await first.promise;
    const swInUse = slot(await getCodecInfo(), 'swVideoDecode')?.inUse ?? 0;
    const seeks: number[] = [];
    for (const t of BFRAME_TARGETS_US) {
      seeks.push((await player.seekTo(t)).actualUs);
    }
    const steps: number[] = [];
    steps.push((await player.seekTo(2_345_000)).actualUs);
    steps.push((await player.stepFrame(1)).actualUs);
    steps.push((await player.stepFrame(1)).actualUs);
    steps.push((await player.stepFrame(-1)).actualUs);
    steps.push((await player.seekBy(-1_300_000)).actualUs);
    const snap = await player.getStatus();
    return {
      name: software ? 'bframe_seek_software' : 'bframe_seek_default',
      ok:
        firstFrame != null &&
        (!software || swInUse >= 1) &&
        sameUs(seeks, BFRAME_EXPECTED_US) &&
        sameUs(steps, BFRAME_STEPS_US) &&
        snap.positionUs === BFRAME_STEPS_US[BFRAME_STEPS_US.length - 1],
      swVideoDecodeInUse: swInUse,
      targetsUs: BFRAME_TARGETS_US,
      actualUs: seeks,
      expectedUs: BFRAME_EXPECTED_US,
      stepsUs: steps,
      expectedStepsUs: BFRAME_STEPS_US,
      positionAfterUs: snap.positionUs,
    };
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await releasePipelineVideoBuffer(buffer).catch(() => undefined);
  }
}

/**
 * A live buffer fed a B-frame clip (packets in decode order) orders its frames
 * by presentation time: an exact seek of a preview on it lands on the frame a
 * preview of the same clip opened offline lands on, while it records, and
 * both land on the nearest frame. After finalize the buffer has one end: the
 * preview's duration, the live edge, the seekable end, and the export of the
 * finished buffer reopened.
 */
async function liveBFrameChecks(show: ShowPlayer): Promise<CaseResult[]> {
  const out: CaseResult[] = [];
  const clip = fileSourceFromBundledPath(TEST_VIDEO_CODEC_FILES.h264_720p_5s_b);
  const targetsUs = BFRAME_TARGETS_US;
  const seekAll = async (player: VideoPreviewPlayer) => {
    const first = waitEvent(player, 'firstFrameRendered', 10000);
    show(player);
    await first.promise;
    const got: number[] = [];
    for (const t of targetsUs) {
      got.push((await player.seekTo(t)).actualUs);
    }
    show(null);
    await sleep(200);
    return got;
  };
  const offline = await createOfflineVideoBufferFromFile(clip);
  const live = await createEmptyLiveVideoBuffer({ ringMs: 30_000 });
  const exportPath = `${baseDir()}/bframe_export.mp4`;
  try {
    const offPlayer = await createCheckPlayer(offline, {
      audio: { source: 'none' },
    });
    const oracle = await seekAll(offPlayer);
    await offPlayer.destroy();

    await ingestFileToLiveVideoBuffer(clip, live, { pacing: 'asFast' });
    const livePlayer = await createCheckPlayer(live, {
      audio: { source: 'none' },
      live: { startAt: 'oldest' },
    });
    const onLive = await seekAll(livePlayer);
    out.push({
      name: 'live_bframe_seek',
      ok: sameUs(onLive, oracle) && sameUs(oracle, BFRAME_EXPECTED_US),
      targetsUs,
      expectedUs: BFRAME_EXPECTED_US,
      offlineActualUs: oracle,
      liveActualUs: onLive,
    });

    const finished = await finalizeLiveVideoBuffer(live);
    // The preview learns the finish at its next live refresh (100 ms).
    await sleep(400);
    const snap = await livePlayer.getStatus();
    await livePlayer.destroy();
    const info = (await getPipelineVideoBufferInfo(live.bufferId)) as {
      frameCount: number;
      liveEdgeUs?: number;
      seekableEndUs?: number;
    };
    // The export and its reopen: a failure is this case's result, not the step's.
    let exportError: string | null = null;
    let back: { frameCount: number; seekableEndUs?: number } | null = null;
    try {
      await exportVideo(finished, { kind: 'fs', path: exportPath }, 'mp4', {
        audio: { source: 'none' },
      });
      const reopened = await createOfflineVideoBufferFromFile({
        kind: 'fs',
        path: exportPath,
      });
      back = await getPipelineVideoBufferInfo(reopened);
      await releasePipelineVideoBuffer(reopened);
    } catch (e) {
      exportError = String(e);
    }
    const edgeUs = info.liveEdgeUs ?? -1;
    const exportedEndUs = back ? back.seekableEndUs ?? -1 : null;
    out.push({
      name: 'live_bframe_finished_end',
      ok:
        snap.durationUs != null &&
        Math.abs(snap.durationUs - edgeUs) <= 1 &&
        info.seekableEndUs === info.liveEdgeUs &&
        Math.abs(snap.seekableRange.endUs - edgeUs) <= 1 &&
        back != null &&
        back.frameCount === info.frameCount &&
        exportedEndUs != null &&
        Math.abs(exportedEndUs - edgeUs) <= 1000,
      frameCount: info.frameCount,
      liveEdgeUs: edgeUs,
      seekableEndUs: info.seekableEndUs ?? -1,
      previewDurationUs: snap.durationUs,
      previewSeekableEndUs: snap.seekableRange.endUs,
      exportedFrameCount: back?.frameCount ?? null,
      exportedEndUs,
      exportError,
    });
  } finally {
    show(null);
    await releasePipelineVideoBuffer(live).catch(() => undefined);
    await releasePipelineVideoBuffer(offline).catch(() => undefined);
  }
  return out;
}

export async function runPreviewChecks(
  clip: FileSource,
  show: ShowPlayer,
  showSecond: ShowPlayer
): Promise<void> {
  const dir = baseDir();
  const cases: CaseResult[] = [];
  let error: string | null = null;
  requestedRenderer = await readRequestedRenderer(dir);
  const renderer = requestedRenderer ?? 'auto';
  const { only, repeat } = await readRequestedSteps(dir);
  console.log(
    `[PREVIEW-CHECKS] renderer ${renderer}${
      only ? ` only ${only.join(',')}` : ''
    } repeat ${repeat}`
  );
  const save = () =>
    writeFile(
      `${dir}/result.json`,
      JSON.stringify(
        { platform: Platform.OS, renderer, cases, error },
        null,
        2
      ),
      'utf8'
    );
  const step = async (name: string, run: () => Promise<void>) => {
    if (only && !only.includes(name)) return;
    for (let round = 0; round < repeat; round++) {
      try {
        await run();
      } catch (e) {
        cases.push({ name, ok: false, error: String(e) });
      }
      await save();
      console.log(`[PREVIEW-CHECKS] ${name} done`);
    }
  };
  try {
    await step('clip', async () => {
      cases.push(...(await clipChecks(clip, show)));
    });
    await step('live_start', async () => {
      cases.push(...(await liveStartChecks(clip, show)));
    });
    await step('live_resync', async () => {
      cases.push(await liveResyncCheck(clip, show));
    });
    await step('live_growing', async () => {
      cases.push(await loadGuarded(() => liveGrowingCheck(clip, show)));
    });
    await step('ingest_while_live', async () => {
      cases.push(...(await ingestWhileLiveChecks(clip, show)));
    });
    await step('audio_edge', async () => {
      cases.push(...(await audioEdgeChecks(clip, show)));
    });
    await step('eviction', async () => {
      cases.push(await evictionCheck(clip, show));
    });
    await step('no_audio_paced', async () => {
      cases.push(await noAudioPacingCheck(clip, show));
    });
    await step('attach_before_codec_config', async () => {
      cases.push(await attachBeforeConfigCheck(clip, show));
    });
    await step('catchup_after_hold', async () => {
      cases.push(await catchUpCheck(show));
    });
    await step('live_audio_stall_resume', async () => {
      cases.push(await loadGuarded(() => audioStallResumeCheck(show)));
    });
    await step('audio_underruns', async () => {
      cases.push(await loadGuarded(() => underrunCheck(clip, show)));
    });
    await step('live_image_ingest_order', async () => {
      cases.push(await liveImageOrderCheck());
    });
    await step('keyframe_seek_no_drops', async () => {
      cases.push(await loadGuarded(() => keyframeSeekDropsCheck(clip, show)));
    });
    await step('play_pause_idempotent', async () => {
      cases.push(await playPauseIdempotentCheck(clip, show));
    });
    await step('live_resync_with_sound', async () => {
      cases.push(await resyncWithSoundCheck(show));
    });
    await step('display_decoder_busy', async () => {
      cases.push(await decoderBusyCheck(clip, show, showSecond));
    });
    await step('play_without_view', async () => {
      cases.push(await playWithoutViewCheck(clip));
    });
    await step('live_bframe', async () => {
      cases.push(...(await liveBFrameChecks(show)));
    });
    await step('bframe_seek_default', async () => {
      cases.push(await bframeSeekCheck(show, false));
    });
    await step('bframe_seek_software', async () => {
      cases.push(await bframeSeekCheck(show, true));
    });
  } catch (e) {
    error = String(e);
  }
  await save();
  await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
    () => undefined
  );
  for (const c of cases) {
    console.log(
      `[PREVIEW-CHECKS] ${
        c.ok ? 'PASS' : c.inconclusive != null ? 'INCONCLUSIVE' : 'FAIL'
      } ${c.name} ${JSON.stringify(c)}`
    );
  }
  const inconclusive = cases.filter((c) => c.inconclusive != null).length;
  console.log(
    `[PREVIEW-CHECKS] finished ${cases.filter((c) => c.ok).length}/${
      cases.length
    } inconclusive=${inconclusive}`
  );
}
