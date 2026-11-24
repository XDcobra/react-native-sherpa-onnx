import { Platform } from 'react-native';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  DocumentDirectoryPath,
  ExternalDirectoryPath,
  exists,
  mkdir,
  moveFile,
  readFile,
  unlink,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import {
  createOfflineVideoBufferFromFile,
  releaseVideoBuffer,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  createVideoPreviewPlayer,
  type VideoPreviewPlayer,
  type VideoPreviewSnapshot,
} from 'react-native-sherpa-onnx/videopreview';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';
import {
  buildLayersComposition,
  buildPreviewComposition,
  CLAP_CLIP,
  type PreviewPresetId,
} from './compositionPreviewPresets';

/**
 * The long A/V sync run (S1). A request file `p5-sync/request.json` in the
 * app's documents directory starts it on the Composition screen:
 *
 *   { "preset": "bed", "durationMs": 600000, "logEveryMs": 10000 }
 *
 * The preset's composition plays in the screen's view for `durationMs` (the
 * `long` preset is one composition that long, no loop). Every
 * `logEveryMs` the run logs `[P5-SYNC] t=…` with the preview's own A/V offset
 * (audio minus picture at the moment a frame goes to the display, from the
 * audio output's timestamps), its drift (slope over the run), dropped frames
 * and audio underruns; at the end `[P5-SYNC] finished`, and `p5-sync/result.json`
 * holds the series. A host script reads the same values from logcat and the
 * display's own frame record (SurfaceFlinger) for the flash.
 *
 * iOS: `<app container>/Documents/p5-sync/`. Android:
 * `/sdcard/Android/data/<package>/files/p5-sync/`.
 */
export const SYNC_DIR_NAME = 'p5-sync';

export function syncBaseDir(): string {
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  return `${base}/${SYNC_DIR_NAME}`;
}

export type SyncRequest = {
  preset?: PreviewPresetId;
  durationMs?: number;
  logEveryMs?: number;
  /** Also drive the player through play, pause, seeks into a blank and a seam, a step and an update (function check). */
  functionChecks?: boolean;
  /** `layers` (S6): the clip and the layer clips, file names inside `p5-sync/in/`. */
  clip?: string;
  layerClips?: string[];
};

type FunctionLine = { step: string; ok: boolean; detail: string };

/** The function check: what the controls do on the composition's output timeline. */
async function runFunctionChecks(
  player: VideoPreviewPlayer,
  log: (l: FunctionLine) => void
): Promise<void> {
  const check = async (step: string, fn: () => Promise<string | true>) => {
    try {
      const r = await fn();
      log({ step, ok: r === true, detail: r === true ? 'ok' : r });
    } catch (e) {
      log({
        step,
        ok: false,
        detail: e instanceof Error ? e.message : String(e),
      });
    }
  };
  const snap = () => player.getSnapshot();
  await check('plays', async () => {
    await player.play();
    await sleep(1500);
    const s = await snap();
    return s.state === 'playing' && s.positionMs > 400
      ? true
      : `${s.state} ${s.positionMs}`;
  });
  await check('pause holds the position', async () => {
    await player.pause();
    const a = await snap();
    await sleep(800);
    const b = await snap();
    return b.state === 'paused' && Math.abs(b.positionMs - a.positionMs) < 50
      ? true
      : `${b.state} ${a.positionMs} -> ${b.positionMs}`;
  });
  await check('seek into the blank (2.4 s)', async () => {
    const r = await player.seekTo(2400, { mode: 'exact' });
    await sleep(500);
    const s = await snap();
    return s.state === 'paused' && s.positionMs >= 2300 && s.positionMs <= 2500
      ? true
      : `${s.state} ${s.positionMs} (${r.status})`;
  });
  await check('step crosses the blank', async () => {
    const a = await snap();
    await player.stepFrame(1);
    await sleep(400);
    const b = await snap();
    return b.positionMs > a.positionMs && b.positionMs - a.positionMs < 100
      ? true
      : `${a.positionMs} -> ${b.positionMs}`;
  });
  await check('play across a seam (from 1.7 s)', async () => {
    await player.seekTo(1700, { mode: 'exact' });
    await player.play();
    await sleep(2200);
    const s = await snap();
    return s.state === 'playing' &&
      s.positionMs > 3500 &&
      s.stats.audioUnderruns === 0
      ? true
      : `${s.state} ${s.positionMs} underruns ${s.stats.audioUnderruns}`;
  });
  await check('update while playing (1 s blank)', async () => {
    const before = await snap();
    const composition = before.composition;
    if (!composition) return 'no composition';
    await player.updateComposition({
      segments: [
        { fromUs: 2_000_000, toUs: 4_000_000 },
        { blankUs: 1_000_000 },
        { fromUs: 0, toUs: 2_000_000 },
        { fromUs: 6_000_000, toUs: 8_000_000 },
      ],
      audio: { source: 'none' },
    });
    await sleep(1200);
    const after = await snap();
    return after.state === 'playing' &&
      (after.composition?.durationMs ?? 0) > composition.durationMs + 400
      ? true
      : `${after.state} ${composition.durationMs} -> ${after.composition?.durationMs}`;
  });
  await check('plays to the end', async () => {
    const s0 = await snap();
    await player.seekTo((s0.durationMs ?? 0) - 400, { mode: 'exact' });
    await player.play();
    await sleep(1500);
    const s = await snap();
    return s.state === 'ended' ? true : `${s.state} ${s.positionMs}`;
  });
}

export async function syncRequestExists(): Promise<boolean> {
  try {
    return await exists(`${syncBaseDir()}/request.json`);
  } catch {
    return false;
  }
}

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

type SeriesPoint = {
  tSec: number;
  state: string;
  positionMs: number;
  offsetMs: number | null;
  windowMaxAbsMs: number | null;
  meanMs: number | null;
  maxAbsMs: number | null;
  driftMsPerMin: number | null;
  frames: number;
  dropped: number;
  presented: number;
  underruns: number;
  fps: number;
  /** Render thread and GPU per frame (ms), decoders open (S6). */
  renderMs: number | null;
  gpuMs: number | null;
  decoders: string[];
};

function point(tSec: number, s: VideoPreviewSnapshot): SeriesPoint {
  const sy = s.stats.sync;
  const r = s.stats.renderer;
  return {
    tSec,
    state: s.state,
    positionMs: s.positionMs,
    offsetMs: sy?.offsetMs ?? null,
    windowMaxAbsMs: sy?.windowMaxAbsMs ?? null,
    meanMs: sy?.meanMs ?? null,
    maxAbsMs: sy?.maxAbsMs ?? null,
    driftMsPerMin: sy?.driftMsPerMin ?? null,
    frames: sy?.frames ?? 0,
    dropped: r?.framesDropped ?? 0,
    presented: r?.framesPresented ?? 0,
    underruns: s.stats.audioUnderruns,
    fps: r?.fps ?? 0,
    renderMs: r?.renderMsPerFrame ?? null,
    gpuMs: r?.gpuMsPerFrame ?? null,
    decoders: (r?.decoders ?? []).map(
      (d) =>
        `${(d as { source?: number }).source ?? 0}:${d.provider}/${d.path}${
          (d as { tier?: string }).tier
            ? `/${(d as { tier?: string }).tier}`
            : ''
        }`
    ),
  };
}

/** Runs the request; `show` puts the player into the screen's view (or null). */
export async function runSyncRequest(
  show: (p: VideoPreviewPlayer | null) => void,
  report: (lines: string[]) => void
): Promise<void> {
  const dir = syncBaseDir();
  const requestPath = `${dir}/request.json`;
  let req: SyncRequest = {};
  try {
    req = JSON.parse(await readFile(requestPath, 'utf8')) as SyncRequest;
  } catch {
    // defaults
  }
  const preset = req.preset ?? 'bed';
  const durationMs = req.durationMs ?? 600_000;
  const every = req.logEveryMs ?? 10_000;
  const series: SeriesPoint[] = [];
  const functionLines: FunctionLine[] = [];
  let error: string | undefined;
  let video: Awaited<
    ReturnType<typeof createOfflineVideoBufferFromFile>
  > | null = null;
  let player: VideoPreviewPlayer | null = null;
  try {
    const inFile = (name: string): FileSource => ({
      kind: 'fs',
      path: `${dir}/in/${name}`,
    });
    video = await createOfflineVideoBufferFromFile(
      preset === 'layers' && req.clip
        ? inFile(req.clip)
        : fileSourceFromBundledPath(CLAP_CLIP)
    );
    const clipUs = Math.max(
      1,
      (video.info.seekableEndUs ?? 0) - (video.info.seekableStartUs ?? 0)
    );
    player = await createVideoPreviewPlayer(video, {
      renderer: 'auto',
      loop: preset !== 'long' && !req.functionChecks,
      pauseOnBackground: false,
      composition:
        preset === 'clip'
          ? undefined
          : preset === 'layers'
          ? buildLayersComposition(clipUs, (req.layerClips ?? []).map(inFile))
          : buildPreviewComposition(preset, video, durationMs + 5_000),
    });
    show(player);
    for (let i = 0; i < 50; i += 1) {
      const s = await player.getSnapshot();
      if (s.videoAttached && s.stats.renderer != null) break;
      await sleep(100);
    }
    await player.play();
    if (req.functionChecks) {
      await runFunctionChecks(player, (l) => {
        functionLines.push(l);
        console.log(
          `[P5-SYNC] fn ${l.ok ? 'ok  ' : 'FAIL'} ${l.step}: ${l.detail}`
        );
      });
    }
    console.log(`[P5-SYNC] start preset=${preset} durationMs=${durationMs}`);
    const t0 = Date.now();
    for (;;) {
      await sleep(every);
      const t = (Date.now() - t0) / 1000;
      const s = await player.getSnapshot();
      const p = point(t, s);
      series.push(p);
      console.log(
        `[P5-SYNC] t=${t.toFixed(0)} state=${p.state} pos=${p.positionMs} ` +
          `offset=${p.offsetMs?.toFixed(2)} winMax=${p.windowMaxAbsMs?.toFixed(
            2
          )} ` +
          `mean=${p.meanMs?.toFixed(2)} max=${p.maxAbsMs?.toFixed(2)} ` +
          `drift=${p.driftMsPerMin?.toFixed(3)} frames=${p.frames} ` +
          `dropped=${p.dropped} presented=${p.presented} underruns=${p.underruns} ` +
          `fps=${p.fps.toFixed(1)} renderMs=${p.renderMs?.toFixed(1)} ` +
          `gpuMs=${p.gpuMs?.toFixed(1)} decoders=${p.decoders.join(',')}`
      );
      report([
        `sync run: ${t.toFixed(0)} / ${(durationMs / 1000).toFixed(0)} s`,
        `offset ${p.offsetMs?.toFixed(2)} ms · mean ${p.meanMs?.toFixed(
          2
        )} · drift ${p.driftMsPerMin?.toFixed(3)} ms/min · dropped ${
          p.dropped
        } · underruns ${p.underruns}`,
      ]);
      if (Date.now() - t0 >= durationMs) break;
    }
  } catch (e) {
    error = e instanceof Error ? e.message : String(e);
    console.log(`[P5-SYNC] error ${error}`);
  } finally {
    show(null);
    await player?.release().catch(() => {});
    if (video) await releaseVideoBuffer(video).catch(() => {});
  }
  try {
    await mkdir(dir);
  } catch {
    // exists
  }
  await writeFile(
    `${dir}/result.json`,
    JSON.stringify(
      { preset, durationMs, error, functionLines, series },
      null,
      1
    ),
    'utf8'
  );
  try {
    await unlink(`${dir}/request.done.json`).catch(() => {});
    await moveFile(requestPath, `${dir}/request.done.json`);
  } catch {
    // ignore
  }
  console.log('[P5-SYNC] finished');
}
