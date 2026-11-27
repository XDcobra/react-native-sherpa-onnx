import { Platform } from 'react-native';
import {
  DocumentDirectoryPath,
  ExternalDirectoryPath,
  exists,
  moveFile,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import {
  createEmptyLiveVideoBuffer,
  createOfflineVideoBufferFromFile,
  exportVideo,
  finalizeLiveVideoBuffer,
  getVideoBufferInfo,
  ingestFileToLiveVideoBuffer,
  releaseVideoBuffer,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  createVideoPreviewPlayer,
  type VideoPreviewEventOf,
  type VideoPreviewEventType,
  type VideoPreviewPlayer,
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

/** One frame of the bundled clip (30 fps). */
const FRAME_MS = 1000 / 30;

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
    keys === 'actualMs,requestedMs,status' &&
    typeof r.status === 'string' &&
    Number.isFinite(r.requestedMs) &&
    Number.isFinite(r.actualMs)
  );
}

async function clipChecks(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult[]> {
  const out: CaseResult[] = [];
  const buffer = await createOfflineVideoBufferFromFile(clip);
  const player = await createVideoPreviewPlayer(buffer, { startAtMs: 1500 });
  try {
    const first = waitEvent(player, 'firstFrameRendered', 10000);
    show(player);
    const ev = await first.promise;
    const snap = await player.getSnapshot();
    out.push({
      name: 'clip_startAtMs_1500',
      ok:
        player.initialSnapshot.positionMs >= 1500 &&
        ev != null &&
        ev.positionMs >= 1500 &&
        snap.positionMs >= 1500,
      initialPositionMs: player.initialSnapshot.positionMs,
      firstFramePositionMs: ev?.positionMs ?? null,
      positionMsAfterFirstFrame: snap.positionMs,
    });

    const before = (await player.getSnapshot()).positionMs;
    const step = await player.stepFrame(1);
    const step2 = await player.stepFrame(-1);
    out.push({
      name: 'stepFrame_result',
      ok:
        seekShape(step) &&
        seekShape(step2) &&
        step.actualMs > before &&
        step2.actualMs < step.actualMs,
      positionBeforeMs: before,
      forward: step,
      back: step2,
    });

    await player.seekTo(1000);
    await sleep(300);
    const at = (await player.getSnapshot()).positionMs;
    const by = await player.seekBy(500);
    const byBack = await player.seekBy(-300);
    out.push({
      name: 'seekBy_result',
      ok:
        seekShape(by) &&
        seekShape(byBack) &&
        by.requestedMs === at + 500 &&
        byBack.requestedMs === by.actualMs - 300,
      positionBeforeMs: at,
      plus500: by,
      minus300: byBack,
    });

    // Outside the clip: clamped to its ends, with the request kept.
    const before0 = await player.seekTo(-500);
    const pastEnd = await player.seekTo(60000);
    out.push({
      name: 'seek_clamped',
      ok:
        before0.status === 'clamped' &&
        before0.requestedMs === -500 &&
        before0.actualMs === 0 &&
        pastEnd.status === 'clamped' &&
        pastEnd.requestedMs === 60000 &&
        pastEnd.actualMs > 7900 &&
        pastEnd.actualMs <= 8000,
      beforeStart: before0,
      pastEnd,
    });

    // Two seeks, the second sent before the first one's frame is shown
    // (decoding from the keyframe at 1 s up to 1.9 s takes a while).
    await player.seekTo(500);
    const firstSeek = player.seekTo(1900);
    const secondSeek = player.seekTo(2900);
    const [r1, r2] = await Promise.all([firstSeek, secondSeek]);
    out.push({
      name: 'seek_superseded',
      ok:
        r1.status === 'superseded' &&
        r1.requestedMs === 1900 &&
        r2.status === 'completed' &&
        r2.requestedMs === 2900 &&
        Math.abs(r2.actualMs - 2900) <= FRAME_MS / 2,
      first: r1,
      second: r2,
    });

    // seekCompleted carries the request, not the frame shown.
    const completed = waitEvent(player, 'seekCompleted', 5000);
    const between = await player.seekTo(2010);
    const ev2 = await completed.promise;
    // One millisecond representation on both platforms: frame 46 at 30 fps.
    await player.seekTo(1500);
    const exact = await player.stepFrame(1);
    const snapExact = await player.getSnapshot();
    out.push({
      name: 'seek_values_exact',
      ok:
        between.status === 'completed' &&
        between.requestedMs === 2010 &&
        between.actualMs === 2000 &&
        ev2 != null &&
        ev2.result.requestedMs === 2010 &&
        ev2.result.actualMs === 2000 &&
        exact.requestedMs === 1533.333 &&
        exact.actualMs === 1533.333 &&
        snapExact.positionMs === 1533.333,
      between,
      seekCompleted: ev2,
      stepTo46: exact,
      positionAfterStepMs: snapExact.positionMs,
    });
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await releaseVideoBuffer(buffer);
  }
  return out;
}

async function liveEdgeUs(bufferId: string): Promise<number> {
  const info = (await getVideoBufferInfo(bufferId)) as { liveEdgeUs?: number };
  return info.liveEdgeUs ?? -1;
}

async function liveStartChecks(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult[]> {
  const out: CaseResult[] = [];
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  try {
    // The clip goes in at once; the buffer keeps recording until finalize.
    await ingestFileToLiveVideoBuffer(clip, live, { pacing: 'asFast' });
    const edgeAtCreateUs = await liveEdgeUs(live.bufferId);
    const atEdge = await createVideoPreviewPlayer(live, {
      audio: { source: 'none' },
      live: { startAt: 'liveEdge', targetLatencyMs: 500 },
    });
    const oldest = await createVideoPreviewPlayer(live, {
      audio: { source: 'none' },
      live: { startAt: 'oldest' },
    });
    const e = atEdge.initialSnapshot;
    const o = oldest.initialSnapshot;
    const toEdge = await oldest.seekToLiveEdge();
    const afterEdge = await oldest.getSnapshot();
    await oldest.destroy();
    out.push({
      name: 'seekToLiveEdge_result',
      ok:
        seekShape(toEdge) &&
        Math.abs(toEdge.requestedMs - edgeAtCreateUs / 1000) <= 1 &&
        Math.abs(toEdge.actualMs - (edgeAtCreateUs / 1000 - 1000)) <= 1 &&
        afterEdge.atLiveEdge === true,
      result: toEdge,
      atLiveEdgeAfter: afterEdge.atLiveEdge,
    });
    out.push({
      name: 'live_startAt',
      ok:
        e.atLiveEdge === true &&
        Math.abs(e.positionMs - (edgeAtCreateUs / 1000 - 500)) <= 120 &&
        o.atLiveEdge === false &&
        o.positionMs === o.seekableRange.startMs,
      edgeAtCreateMs: edgeAtCreateUs / 1000,
      liveEdge: {
        positionMs: e.positionMs,
        liveEdgeMs: e.liveEdgeMs,
        atLiveEdge: e.atLiveEdge,
      },
      oldest: {
        positionMs: o.positionMs,
        seekableStartMs: o.seekableRange.startMs,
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
    let maxPastEdgeMs = -Infinity;
    for (let i = 0; i < 6; i++) {
      await sleep(500);
      const s = await atEdge.getSnapshot();
      // The buffer's own edge, read after the snapshot (the snapshot's is up
      // to 100 ms old).
      const edgeMs = (await liveEdgeUs(live.bufferId)) / 1000;
      maxPastEdgeMs = Math.max(maxPastEdgeMs, s.positionMs - edgeMs);
      samples.push({
        state: s.state,
        positionMs: s.positionMs,
        edgeMs,
        atLiveEdge: s.atLiveEdge,
        framesRendered: s.stats.framesRendered,
      });
    }
    const last = await atEdge.getSnapshot();
    const edgeBeforeFinishMs = (await liveEdgeUs(live.bufferId)) / 1000;
    const ended = waitEvent(atEdge, 'ended', 15000);
    await finalizeLiveVideoBuffer(live);
    const endEv = await ended.promise;
    const fin = await atEdge.getSnapshot();
    offStates();
    out.push({
      name: 'live_follow_then_finish',
      ok:
        (last.state === 'playing' || last.state === 'buffering') &&
        last.liveEdgeMs != null &&
        last.positionMs >= e.positionMs + 400 &&
        last.stats.framesRendered > 0 &&
        endEv != null &&
        fin.durationMs != null,
      samples,
      ended: endEv != null,
      afterFinish: {
        state: fin.state,
        positionMs: fin.positionMs,
        durationMs: fin.durationMs,
      },
    });
    out.push({
      name: 'live_edge_never_passed',
      ok:
        maxPastEdgeMs <= FRAME_MS + 1 &&
        states.has('buffering') &&
        last.state === 'buffering' &&
        last.positionMs <= edgeBeforeFinishMs + FRAME_MS,
      maxPastEdgeMs,
      statesSeen: [...states],
      lastState: last.state,
      lastPositionMs: last.positionMs,
      edgeMs: edgeBeforeFinishMs,
    });
    show(null);
    await sleep(200);
    await atEdge.destroy();
  } finally {
    await releaseVideoBuffer(live).catch(() => undefined);
  }
  return out;
}

async function liveResyncCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // The preview follows an empty recording buffer, then the producer delivers
  // the whole clip at once: the edge is far ahead of the playhead.
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  const player = await createVideoPreviewPlayer(live, {
    audio: { source: 'none' },
    live: { startAt: 'liveEdge', targetLatencyMs: 500, maxLatencyMs: 1500 },
  });
  try {
    const resync = waitEvent(player, 'liveEdgeResync', 10000);
    await player.play();
    await ingestFileToLiveVideoBuffer(clip, live, { pacing: 'asFast' });
    const edgeMs = (await liveEdgeUs(live.bufferId)) / 1000;
    show(player);
    const ev = await resync.promise;
    await sleep(1000);
    const after = await player.getSnapshot();
    show(null);
    await sleep(200);
    return {
      name: 'live_resync',
      ok:
        ev != null &&
        ev.lagMs > 1500 &&
        Math.abs(ev.newMs - (edgeMs - 500)) <= 120 &&
        after.atLiveEdge === true,
      edgeMs,
      event: ev,
      after: {
        state: after.state,
        positionMs: after.positionMs,
        liveEdgeMs: after.liveEdgeMs,
        atLiveEdge: after.atLiveEdge,
      },
    };
  } finally {
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releaseVideoBuffer(live).catch(() => undefined);
  }
}

async function liveGrowingCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // Packets arrive while the preview plays: a realtime ingest into a buffer
  // the preview follows from the start. The ingest runs on a native worker,
  // so the preview's snapshot and the buffer's edge are read while it runs.
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  const player = await createVideoPreviewPlayer(live, {
    audio: { source: 'none' },
  });
  const progress: Array<{ positionMs: number; liveEdgeMs: number | null }> = [];
  let resyncs = 0;
  let endedBeforeFinish = false;
  const offs = [
    player.addListener('progress', (e) =>
      progress.push({ positionMs: e.positionMs, liveEdgeMs: e.liveEdgeMs })
    ),
    player.addListener('liveEdgeResync', () => {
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
    let maxPastEdgeMs = -Infinity;
    let samples = 0;
    while (!ingestDone) {
      await sleep(400);
      const s = await player.getSnapshot();
      const edgeMs = (await liveEdgeUs(live.bufferId)) / 1000;
      maxPastEdgeMs = Math.max(maxPastEdgeMs, s.positionMs - edgeMs);
      samples += 1;
    }
    await ingest;
    const snap = await player.getSnapshot();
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
        lastProgress.positionMs > 6000 &&
        (lastProgress.liveEdgeMs ?? 0) > 7000 &&
        (snap.state === 'playing' || snap.state === 'buffering') &&
        snap.stats.framesRendered > 100 &&
        samples >= 10 &&
        maxPastEdgeMs <= FRAME_MS + 1,
      snapshotsDuringIngest: samples,
      maxPastEdgeMs,
      progressEvents: progress.length,
      firstProgress: progress[0] ?? null,
      lastProgress: lastProgress ?? null,
      resyncs,
      endedBeforeFinish,
      afterIngest: {
        state: snap.state,
        positionMs: snap.positionMs,
        liveEdgeMs: snap.liveEdgeMs,
        framesRendered: snap.stats.framesRendered,
        framesDropped: snap.stats.framesDropped,
      },
    };
  } finally {
    for (const off of offs) off();
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releaseVideoBuffer(live).catch(() => undefined);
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
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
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
    const during = await getVideoBufferInfo(live.bufferId);
    const infoMs = Date.now() - t0;
    const t1 = Date.now();
    player = await createVideoPreviewPlayer(live, {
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
    let maxPastEdgeMs = -Infinity;
    for (let i = 0; i < 8; i++) {
      await sleep(300);
      const s = await p.getSnapshot();
      const edgeMs = (await liveEdgeUs(live.bufferId)) / 1000;
      maxPastEdgeMs = Math.max(maxPastEdgeMs, s.positionMs - edgeMs);
      samples.push({
        state: s.state,
        positionMs: s.positionMs,
        edgeMs,
        audio: s.audio.status,
        framesRendered: s.stats.framesRendered,
      });
    }
    const firstS = samples[0]!;
    const lastS = samples[samples.length - 1]!;
    out.push({
      name: 'live_audio_follow',
      ok:
        p.initialSnapshot.audio.status === 'playing' &&
        lastS.audio === 'playing' &&
        (lastS.state === 'playing' || lastS.state === 'buffering') &&
        (lastS.positionMs as number) > (firstS.positionMs as number) + 1200 &&
        (lastS.framesRendered as number) > 30 &&
        maxPastEdgeMs <= FRAME_MS + 1 &&
        ingestDoneAt === 0,
      initialAudio: p.initialSnapshot.audio,
      maxPastEdgeMs,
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
    await releaseVideoBuffer(live).catch(() => undefined);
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
    let maxPastEdgeMs = -Infinity;
    const rows: Array<Record<string, unknown>> = [];
    for (let i = 0; i < n; i++) {
      await sleep(everyMs);
      const s = await p.getSnapshot();
      const edgeMs = (await liveEdgeUs(bufferId)) / 1000;
      maxPastEdgeMs = Math.max(maxPastEdgeMs, s.positionMs - edgeMs);
      rows.push({
        state: s.state,
        positionMs: s.positionMs,
        edgeMs,
        audio: s.audio.status,
      });
    }
    return { maxPastEdgeMs, rows };
  };

  const stalled = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  await ingestFileToLiveVideoBuffer(clip, stalled, { pacing: 'asFast' });
  const p1 = await createVideoPreviewPlayer(stalled, {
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
        p1.initialSnapshot.audio.status === 'playing' &&
        states.has('buffering') &&
        lastRow.state === 'buffering' &&
        r.maxPastEdgeMs <= FRAME_MS + 1,
      maxPastEdgeMs: r.maxPastEdgeMs,
      statesSeen: [...states],
      last: lastRow,
    });
  } finally {
    show(null);
    await sleep(200);
    await p1.destroy();
    await finalizeLiveVideoBuffer(stalled).catch(() => undefined);
    await releaseVideoBuffer(stalled).catch(() => undefined);
  }

  const growing = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  const ingest = ingestFileToLiveVideoBuffer(clip, growing, {
    pacing: 'realtime',
  });
  await sleep(500);
  const p2 = await createVideoPreviewPlayer(growing, {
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
        r.maxPastEdgeMs <= FRAME_MS + 1 &&
        (lastRow.positionMs as number) - (first.positionMs as number) > 1000 &&
        lastRow.audio === 'playing',
      maxPastEdgeMs: r.maxPastEdgeMs,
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
    await releaseVideoBuffer(growing).catch(() => undefined);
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
    ringSeconds: 2,
    retention: 'none',
  });
  const ingest = ingestFileToLiveVideoBuffer(clip, live, {
    pacing: 'realtime',
  });
  await sleep(500);
  const player = await createVideoPreviewPlayer(live, {
    audio: { source: 'none' },
    live: { startAt: 'oldest' },
  });
  try {
    const events: Array<{ previousMs: number; newMs: number }> = [];
    const off = player.addListener('positionEvicted', (e) =>
      events.push({ previousMs: e.previousMs, newMs: e.newMs })
    );
    show(player);
    await ingest;
    await sleep(1500);
    off();
    const snap = await player.getSnapshot();
    const info = (await getVideoBufferInfo(live.bufferId)) as {
      seekableStartUs?: number;
      ringEvictedFrames?: number;
    };
    const startMs = (info.seekableStartUs ?? 0) / 1000;
    const ev = events[0] ?? null;
    return {
      name: 'position_evicted',
      ok:
        ev != null &&
        ev.previousMs < 1000 &&
        ev.newMs > ev.previousMs &&
        startMs >= 4000 &&
        snap.state === 'paused' &&
        snap.positionMs >= startMs &&
        snap.seekableRange.startMs === startMs,
      events,
      ringEvictedFrames: info.ringEvictedFrames ?? null,
      after: {
        state: snap.state,
        positionMs: snap.positionMs,
        seekableRange: snap.seekableRange,
      },
      bufferSeekableStartMs: startMs,
    };
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releaseVideoBuffer(live).catch(() => undefined);
  }
}

async function noAudioPacingCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // A live preview without sound plays from the oldest frame of a buffer that
  // holds the whole clip: the picture keeps to the clock (frames handed to the
  // display about as fast as the position moves), it does not race ahead.
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  await ingestFileToLiveVideoBuffer(clip, live, { pacing: 'asFast' });
  const player = await createVideoPreviewPlayer(live, {
    audio: { source: 'none' },
    live: { startAt: 'oldest' },
  });
  try {
    const first = waitEvent(player, 'firstFrameRendered', 8000);
    show(player);
    await first.promise;
    await sleep(300);
    const start = await player.getSnapshot();
    await player.play();
    await sleep(1500);
    const s = await player.getSnapshot();
    const playedFrames = (s.positionMs - start.positionMs) / FRAME_MS;
    const handedFrames = s.stats.framesRendered - start.stats.framesRendered;
    return {
      name: 'live_no_audio_paced',
      ok:
        s.state === 'playing' &&
        s.positionMs - start.positionMs > 1000 &&
        handedFrames <= playedFrames + 20,
      playedMs: s.positionMs - start.positionMs,
      playedFrames,
      handedFrames,
      totalFrames: 240,
    };
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releaseVideoBuffer(live).catch(() => undefined);
  }
}

async function attachBeforeConfigCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // The view attaches to an empty recording buffer: it has no codec config
  // yet. The renderer waits for it and shows the first frame once the
  // producer's first packets arrive, without an error.
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  const player = await createVideoPreviewPlayer(live, {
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
    const before = await player.getSnapshot();
    const first = waitEvent(player, 'firstFrameRendered', 8000);
    await ingestFileToLiveVideoBuffer(clip, live, { pacing: 'asFast' });
    const ev = await first.promise;
    await sleep(300);
    const shown = await player.getSnapshot();
    await player.play();
    await sleep(1000);
    const played = await player.getSnapshot();
    await player.pause();
    const seek = await Promise.race([
      player.seekTo(4000),
      sleep(5000).then(() => null),
    ]);
    return {
      name: 'attach_before_codec_config',
      ok:
        errors.length === 0 &&
        ev != null &&
        shown.videoAttached &&
        shown.stats.framesRendered > 0 &&
        played.positionMs > shown.positionMs + 500 &&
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
        positionMs: played.positionMs,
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
    await releaseVideoBuffer(live).catch(() => undefined);
  }
}

type Sample = { t: number; state: string; positionMs: number; edgeMs: number };
type StateAt = { t: number; state: string; positionMs: number };

/**
 * The media time advanced per wall time after the first hold at or past
 * `fromMs`: from the first sample 300 ms after it played on (past the sound
 * output's restart) to the last sample.
 */
function rateAfterHold(states: StateAt[], samples: Sample[], fromMs = 0) {
  const held = states.findIndex(
    (s) => s.state === 'buffering' && s.positionMs >= fromMs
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
    rate: (last.positionMs - from.positionMs) / (last.t - from.t),
  };
}

async function catchUpCheck(show: ShowPlayer): Promise<CaseResult> {
  // A realtime producer of a clip with B-frames. The preview plays before the
  // producer starts, so it holds at the empty edge first; the producer
  // delivers in real time (the ingest takes the clip's 5 s), so after that
  // hold the preview plays on at the speed of real time.
  const clip = fileSourceFromBundledPath(TEST_VIDEO_CODEC_FILES.h264_720p_5s_b);
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  const player = await createVideoPreviewPlayer(live, {
    audio: { source: 'none' },
    live: { startAt: 'liveEdge', targetLatencyMs: 50 },
  });
  const states: StateAt[] = [];
  const off = player.addListener('stateChanged', (e) =>
    states.push({ t: Date.now(), state: e.state, positionMs: e.positionMs })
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
      const s = await player.getSnapshot();
      const edgeMs = (await liveEdgeUs(live.bufferId)) / 1000;
      samples.push({
        t: Date.now(),
        state: s.state,
        positionMs: s.positionMs,
        edgeMs,
      });
    }
    await ingest;
    const { resumed, rate } = rateAfterHold(states, samples);
    const holds = states.filter((s) => s.state === 'buffering').length;
    const first = samples[0] ?? null;
    const last = samples[samples.length - 1] ?? null;
    const producerRate =
      first && last && last.t > first.t
        ? (last.edgeMs - first.edgeMs) / (last.t - first.t)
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
    await releaseVideoBuffer(live).catch(() => undefined);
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
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  const ingest = ingestFileToLiveVideoBuffer(clip, live, {
    pacing: 'realtime',
  });
  await sleep(400);
  const player = await createVideoPreviewPlayer(live, {
    live: { startAt: 'liveEdge', targetLatencyMs: 50 },
  });
  const states: StateAt[] = [];
  const off = player.addListener('stateChanged', (e) =>
    states.push({ t: Date.now(), state: e.state, positionMs: e.positionMs })
  );
  const samples: Sample[] = [];
  try {
    show(player);
    await sleep(300);
    await player.play();
    let maxPastEdgeMs = -Infinity;
    let audioAtEnd = '';
    for (let i = 0; i < 30; i++) {
      await sleep(150);
      const s = await player.getSnapshot();
      const edgeMs = (await liveEdgeUs(live.bufferId)) / 1000;
      maxPastEdgeMs = Math.max(maxPastEdgeMs, s.positionMs - edgeMs);
      audioAtEnd = s.audio.status;
      samples.push({
        t: Date.now(),
        state: s.state,
        positionMs: s.positionMs,
        edgeMs,
      });
    }
    // The hold at the stall (one right at the start may come first).
    const held =
      states.find((s) => s.state === 'buffering' && s.positionMs >= 1900) ??
      null;
    const { resumed, rate } = rateAfterHold(states, samples, 1900);
    const last = samples[samples.length - 1]!;
    return {
      name: 'live_audio_stall_resume',
      ok:
        player.initialSnapshot.audio.status === 'playing' &&
        held != null &&
        held.positionMs >= 1900 &&
        held.positionMs <= 2034 &&
        resumed != null &&
        last.positionMs > 3200 &&
        rate != null &&
        rate >= 0.85 &&
        rate <= 1.15 &&
        maxPastEdgeMs <= FRAME_MS + 1 &&
        audioAtEnd === 'playing',
      initialAudio: player.initialSnapshot.audio.status,
      heldAt: held,
      resumedAt: resumed,
      rateAfterHold: rate,
      maxPastEdgeMs,
      audioAtEnd,
      states: states.map((s) => s.state),
      last,
      // position / edge / state every 150 ms, from the play
      rows: samples.map(
        (r) =>
          `${r.t - samples[0]!.t}:${Math.round(r.positionMs)}/${Math.round(
            r.edgeMs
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
    await releaseVideoBuffer(live).catch(() => undefined);
  }
}

async function underrunCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // Clean: play, pause, seek, play to the end; the output never runs dry.
  const buffer = await createOfflineVideoBufferFromFile(clip);
  const clean = await createVideoPreviewPlayer(buffer);
  let cleanUnderruns = -1;
  let cleanEnded = false;
  try {
    const first = waitEvent(clean, 'firstFrameRendered', 8000);
    show(clean);
    await first.promise;
    await clean.play();
    await sleep(1500);
    await clean.pause();
    await clean.seekTo(6500);
    const ended = waitEvent(clean, 'ended', 6000);
    await clean.play();
    cleanEnded = (await ended.promise) != null;
    cleanUnderruns = (await clean.getSnapshot()).stats.audioUnderruns;
  } finally {
    show(null);
    await sleep(200);
    await clean.destroy();
    await releaseVideoBuffer(buffer);
  }
  // Starved: a buffer that still records whose sound ends at 1.5 s while its
  // picture goes on to 4 s: the output runs dry while playing.
  const shortAudio = fileSourceFromBundledPath(
    TEST_VIDEO_FILES.PREVIEW_SHORTAUDIO_H264_AAC
  );
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  await ingestFileToLiveVideoBuffer(shortAudio, live, { pacing: 'asFast' });
  const starvedPlayer = await createVideoPreviewPlayer(live, {
    live: { startAt: 'oldest' },
  });
  try {
    const first = waitEvent(starvedPlayer, 'firstFrameRendered', 8000);
    show(starvedPlayer);
    await first.promise;
    await starvedPlayer.play();
    await sleep(3000);
    const s = await starvedPlayer.getSnapshot();
    return {
      name: 'audio_underruns',
      ok: cleanEnded && cleanUnderruns === 0 && s.stats.audioUnderruns >= 1,
      cleanEnded,
      cleanUnderruns,
      starvedUnderruns: s.stats.audioUnderruns,
      starved: {
        initialAudio: starvedPlayer.initialSnapshot.audio.status,
        state: s.state,
        positionMs: s.positionMs,
        audio: s.audio.status,
      },
    };
  } finally {
    show(null);
    await sleep(200);
    await starvedPlayer.destroy();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releaseVideoBuffer(live).catch(() => undefined);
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
  const player = await createVideoPreviewPlayer(buffer, {
    audio: { source: 'none' },
  });
  try {
    const first = waitEvent(player, 'firstFrameRendered', 8000);
    show(player);
    await first.promise;
    const r1 = await player.seekTo(2500, { mode: 'keyframe' });
    const r2 = await player.seekTo(5600, { mode: 'keyframe' });
    await player.play();
    await sleep(700);
    const s = await player.getSnapshot();
    return {
      name: 'keyframe_seek_no_drops',
      ok:
        r1.status === 'completed' &&
        r1.actualMs % 1000 === 0 &&
        r2.status === 'completed' &&
        r2.actualMs % 1000 === 0 &&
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
    await releaseVideoBuffer(buffer);
  }
}

async function playPauseIdempotentCheck(
  clip: FileSource,
  show: ShowPlayer
): Promise<CaseResult> {
  // play() on a playing preview and pause() on a paused one resolve without
  // an error and leave the state as it was.
  const buffer = await createOfflineVideoBufferFromFile(clip);
  const player = await createVideoPreviewPlayer(buffer);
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
    const beforeState = (await player.getSnapshot()).state;
    await call('pause_idle', () => player.pause());
    const readyState = (await player.getSnapshot()).state;
    await call('play_1', () => player.play());
    await call('play_2', () => player.play());
    await sleep(300);
    const playing = await player.getSnapshot();
    await call('pause_1', () => player.pause());
    await call('pause_2', () => player.pause());
    const paused = await player.getSnapshot();
    await sleep(200);
    const stillPaused = await player.getSnapshot();
    return {
      name: 'play_pause_idempotent',
      ok:
        errors.length === 0 &&
        readyState === beforeState &&
        (beforeState === 'ready' || beforeState === 'paused') &&
        playing.state === 'playing' &&
        playing.positionMs > 0 &&
        paused.state === 'paused' &&
        stillPaused.state === 'paused' &&
        Math.abs(stillPaused.positionMs - paused.positionMs) <= FRAME_MS * 2,
      errors,
      beforeState,
      readyState,
      playingState: playing.state,
      pausedState: paused.state,
      positionMs: [
        playing.positionMs,
        paused.positionMs,
        stillPaused.positionMs,
      ],
    };
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await releaseVideoBuffer(buffer);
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
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  const ingest = ingestFileToLiveVideoBuffer(clip, live, {
    pacing: 'realtime',
  });
  await sleep(400);
  const player = await createVideoPreviewPlayer(live, {
    live: { startAt: 'liveEdge', targetLatencyMs: 50, maxLatencyMs: 500 },
  });
  const resyncs: Array<{ lagMs: number; newMs: number; audio?: string }> = [];
  const offResync = player.addListener('liveEdgeResync', (e) => {
    resyncs.push({ lagMs: e.lagMs, newMs: e.newMs });
  });
  const samples: Sample[] = [];
  try {
    show(player);
    await sleep(300);
    await player.play();
    let maxPastEdgeMs = -Infinity;
    let audioAfterResync = '';
    for (let i = 0; i < 30; i++) {
      await sleep(120);
      const s = await player.getSnapshot();
      const edgeMs = (await liveEdgeUs(live.bufferId)) / 1000;
      maxPastEdgeMs = Math.max(maxPastEdgeMs, s.positionMs - edgeMs);
      if (resyncs.length > 0 && audioAfterResync === '') {
        audioAfterResync = s.audio.status;
      }
      samples.push({
        t: Date.now(),
        state: s.state,
        positionMs: s.positionMs,
        edgeMs,
      });
    }
    await ingest;
    const last = samples[samples.length - 1]!;
    const resync = resyncs[resyncs.length - 1] ?? null;
    return {
      name: 'live_resync_with_sound',
      ok:
        player.initialSnapshot.audio.status === 'playing' &&
        resync != null &&
        resync.newMs <= 3000 + FRAME_MS + 1 &&
        audioAfterResync === 'playing' &&
        maxPastEdgeMs <= FRAME_MS + 1 &&
        last.positionMs >= 2900 &&
        last.positionMs <= 3000 + FRAME_MS + 1 &&
        last.edgeMs <= 3000 + FRAME_MS + 1,
      initialAudio: player.initialSnapshot.audio.status,
      resyncs,
      audioAfterResync,
      maxPastEdgeMs,
      last,
      rows: samples.map(
        (r) =>
          `${r.t - samples[0]!.t}:${Math.round(r.positionMs)}/${Math.round(
            r.edgeMs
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
    await releaseVideoBuffer(live).catch(() => undefined);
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
  const first = await createVideoPreviewPlayer(buffer, {
    decodePolicy: 'software',
    audio: { source: 'none' },
  });
  const second = await createVideoPreviewPlayer(buffer, {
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
    const waiting = await second.getSnapshot();
    let playError: string | null = null;
    try {
      await second.play();
    } catch (e) {
      playError = (e as { code?: string }).code ?? String(e);
    }
    const afterReject = await second.getSnapshot();
    const secondShown = waitEvent(second, 'firstFrameRendered', 4000);
    await first.destroy();
    firstReleased = true;
    const t0 = Date.now();
    const secondFrame = await secondShown.promise;
    const attachMs = Date.now() - t0;
    const attached = await second.getSnapshot();
    let playAfter: string | null = 'ok';
    try {
      await second.play();
    } catch (e) {
      playAfter = (e as { code?: string }).code ?? String(e);
    }
    await sleep(600);
    const played = await second.getSnapshot();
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
        played.positionMs > 300 &&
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
        positionMs: played.positionMs,
        framesRendered: played.stats.framesRendered,
      },
    };
  } finally {
    showSecond(null);
    show(null);
    await sleep(200);
    if (!firstReleased) await first.destroy().catch(() => undefined);
    await second.destroy().catch(() => undefined);
    await releaseVideoBuffer(buffer).catch(() => undefined);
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
  const player = await createVideoPreviewPlayer(buffer);
  try {
    await player.play();
    const t0 = Date.now();
    await sleep(1000);
    const s = await player.getSnapshot();
    const elapsed = Date.now() - t0;
    return {
      name: 'play_without_view',
      ok:
        player.initialSnapshot.audio.status === 'playing' &&
        s.state === 'playing' &&
        s.audio.status === 'playing' &&
        s.videoAttached === false &&
        // Red was 0; the output's start-up and a loaded device cost some.
        s.positionMs > 300 &&
        s.positionMs < elapsed + 200,
      state: s.state,
      audio: s.audio.status,
      positionMs: s.positionMs,
      elapsedMs: elapsed,
    };
  } finally {
    await player.destroy();
    await releaseVideoBuffer(buffer).catch(() => undefined);
  }
}

/**
 * Exact seeks into the B-frame clip (decode order 30K 34 32 31 33 38 36 35 37
 * ...): mid-frame and near frame boundaries, inside the window a live seek is
 * not clamped to (edge minus the default target latency of 1 s). Frames 3, 37,
 * 61 and 70 are B-frames, presented before the reference frame decoded ahead
 * of them.
 */
const BFRAME_TARGETS_MS = [101, 1250, 2017, 2345, 3001, 3517, 3950];
/**
 * The frame nearest to each target (frame N at N/30 s; 1250 is the midpoint
 * of frames 37 and 38, the earlier one wins): the same on every platform and
 * display decoder.
 */
const BFRAME_EXPECTED_MS = [
  100, 1233.333, 2033.333, 2333.333, 3000, 3533.333, 3933.333,
];
/**
 * seekTo(2345) (frame 70, a B-frame), stepFrame(+1), stepFrame(+1),
 * stepFrame(-1), seekBy(-1300): each starts from the frame the one before
 * landed on.
 */
const BFRAME_STEPS_MS = [2333.333, 2366.667, 2400, 2366.667, 1066.667];

const sameMs = (a: number[], b: number[]) =>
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
  const player = await createVideoPreviewPlayer(buffer, {
    audio: { source: 'none' },
    ...(software ? { decodePolicy: 'software' as const } : {}),
  });
  try {
    const first = waitEvent(player, 'firstFrameRendered', 10000);
    show(player);
    const firstFrame = await first.promise;
    const swInUse = slot(await getCodecInfo(), 'swVideoDecode')?.inUse ?? 0;
    const seeks: number[] = [];
    for (const t of BFRAME_TARGETS_MS) {
      seeks.push((await player.seekTo(t)).actualMs);
    }
    const steps: number[] = [];
    steps.push((await player.seekTo(2345)).actualMs);
    steps.push((await player.stepFrame(1)).actualMs);
    steps.push((await player.stepFrame(1)).actualMs);
    steps.push((await player.stepFrame(-1)).actualMs);
    steps.push((await player.seekBy(-1300)).actualMs);
    const snap = await player.getSnapshot();
    return {
      name: software ? 'bframe_seek_software' : 'bframe_seek_default',
      ok:
        firstFrame != null &&
        (!software || swInUse >= 1) &&
        sameMs(seeks, BFRAME_EXPECTED_MS) &&
        sameMs(steps, BFRAME_STEPS_MS) &&
        snap.positionMs === BFRAME_STEPS_MS[BFRAME_STEPS_MS.length - 1],
      swVideoDecodeInUse: swInUse,
      targetsMs: BFRAME_TARGETS_MS,
      actualMs: seeks,
      expectedMs: BFRAME_EXPECTED_MS,
      stepsMs: steps,
      expectedStepsMs: BFRAME_STEPS_MS,
      positionAfterMs: snap.positionMs,
    };
  } finally {
    show(null);
    await sleep(200);
    await player.destroy();
    await releaseVideoBuffer(buffer).catch(() => undefined);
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
  const targetsMs = BFRAME_TARGETS_MS;
  const seekAll = async (player: VideoPreviewPlayer) => {
    const first = waitEvent(player, 'firstFrameRendered', 10000);
    show(player);
    await first.promise;
    const got: number[] = [];
    for (const t of targetsMs) {
      got.push((await player.seekTo(t)).actualMs);
    }
    show(null);
    await sleep(200);
    return got;
  };
  const offline = await createOfflineVideoBufferFromFile(clip);
  const live = await createEmptyLiveVideoBuffer({ ringSeconds: 30 });
  const exportPath = `${baseDir()}/bframe_export.mp4`;
  try {
    const offPlayer = await createVideoPreviewPlayer(offline, {
      audio: { source: 'none' },
    });
    const oracle = await seekAll(offPlayer);
    await offPlayer.destroy();

    await ingestFileToLiveVideoBuffer(clip, live, { pacing: 'asFast' });
    const livePlayer = await createVideoPreviewPlayer(live, {
      audio: { source: 'none' },
      live: { startAt: 'oldest' },
    });
    const onLive = await seekAll(livePlayer);
    out.push({
      name: 'live_bframe_seek',
      ok: sameMs(onLive, oracle) && sameMs(oracle, BFRAME_EXPECTED_MS),
      targetsMs,
      expectedMs: BFRAME_EXPECTED_MS,
      offlineActualMs: oracle,
      liveActualMs: onLive,
    });

    const finished = await finalizeLiveVideoBuffer(live);
    // The preview learns the finish at its next live refresh (100 ms).
    await sleep(400);
    const snap = await livePlayer.getSnapshot();
    await livePlayer.destroy();
    const info = (await getVideoBufferInfo(live.bufferId)) as {
      frameCount: number;
      liveEdgeUs?: number;
      seekableEndUs?: number;
    };
    // The export and its reopen: a failure is this case's result, not the step's.
    let exportError: string | null = null;
    let back: { frameCount: number; seekableEndUs?: number } | null = null;
    try {
      await exportVideo(finished, { kind: 'fs', path: exportPath }, 'mp4', {
        includeAudio: false,
      });
      const reopened = await createOfflineVideoBufferFromFile({
        kind: 'fs',
        path: exportPath,
      });
      back = await getVideoBufferInfo(reopened);
      await releaseVideoBuffer(reopened);
    } catch (e) {
      exportError = String(e);
    }
    const edgeMs = (info.liveEdgeUs ?? -1) / 1000;
    const exportedEndMs = back ? (back.seekableEndUs ?? -1) / 1000 : null;
    out.push({
      name: 'live_bframe_finished_end',
      ok:
        snap.durationMs != null &&
        Math.abs(snap.durationMs - edgeMs) <= 0.001 &&
        info.seekableEndUs === info.liveEdgeUs &&
        Math.abs(snap.seekableRange.endMs - edgeMs) <= 0.001 &&
        back != null &&
        back.frameCount === info.frameCount &&
        exportedEndMs != null &&
        Math.abs(exportedEndMs - edgeMs) <= 1,
      frameCount: info.frameCount,
      liveEdgeMs: edgeMs,
      seekableEndMs: (info.seekableEndUs ?? -1) / 1000,
      previewDurationMs: snap.durationMs,
      previewSeekableEndMs: snap.seekableRange.endMs,
      exportedFrameCount: back?.frameCount ?? null,
      exportedEndMs,
      exportError,
    });
  } finally {
    show(null);
    await releaseVideoBuffer(live).catch(() => undefined);
    await releaseVideoBuffer(offline).catch(() => undefined);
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
  const save = () =>
    writeFile(
      `${dir}/result.json`,
      JSON.stringify({ platform: Platform.OS, cases, error }, null, 2),
      'utf8'
    );
  const step = async (name: string, run: () => Promise<void>) => {
    try {
      await run();
    } catch (e) {
      cases.push({ name, ok: false, error: String(e) });
    }
    await save();
    console.log(`[PREVIEW-CHECKS] ${name} done`);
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
