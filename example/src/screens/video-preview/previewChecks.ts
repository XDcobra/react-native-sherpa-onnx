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
  } finally {
    show(null);
    await sleep(200);
    await player.release();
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
  const ingest = ingestFileToLiveVideoBuffer(clip, live, {
    pacing: 'realtime',
  }).catch((e) => ({ error: String(e) }));
  try {
    for (
      let i = 0;
      i < 50 && (await liveEdgeUs(live.bufferId)) < 2500000;
      i++
    ) {
      await sleep(100);
    }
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
    await oldest.release();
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

    // Following the edge while the producer goes on: it keeps playing past the
    // point where the feeder reaches the newest packet (no early end).
    show(atEdge);
    await sleep(800);
    await atEdge.play();
    const samples: unknown[] = [];
    for (let i = 0; i < 6; i++) {
      await sleep(500);
      const s = await atEdge.getSnapshot();
      samples.push({
        state: s.state,
        positionMs: s.positionMs,
        liveEdgeMs: s.liveEdgeMs,
        atLiveEdge: s.atLiveEdge,
        framesRendered: s.stats.framesRendered,
      });
    }
    const last = await atEdge.getSnapshot();
    const ended = waitEvent(atEdge, 'ended', 15000);
    await ingest;
    await finalizeLiveVideoBuffer(live);
    const endEv = await ended.promise;
    const fin = await atEdge.getSnapshot();
    out.push({
      name: 'live_follow_then_finish',
      ok:
        last.state === 'playing' &&
        last.liveEdgeMs != null &&
        last.positionMs > e.positionMs + 1500 &&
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
    show(null);
    await sleep(200);
    await atEdge.release();
  } finally {
    await ingest;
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
    await player.release();
    await finalizeLiveVideoBuffer(live).catch(() => undefined);
    await releaseVideoBuffer(live).catch(() => undefined);
  }
}

export async function runPreviewChecks(
  clip: FileSource,
  show: ShowPlayer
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
  } catch (e) {
    error = String(e);
  }
  await save();
  await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
    () => undefined
  );
  for (const c of cases) {
    console.log(
      `[PREVIEW-CHECKS] ${c.ok ? 'PASS' : 'FAIL'} ${c.name} ${JSON.stringify(
        c
      )}`
    );
  }
  console.log(
    `[PREVIEW-CHECKS] finished ${cases.filter((c) => c.ok).length}/${
      cases.length
    }`
  );
}
