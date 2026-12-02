import { Platform } from 'react-native';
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
  exportVideoFrame,
  releasePipelineVideoBuffer,
  renderVideoThumbnails,
  type ExportVideoCanvas,
  type ExportVideoCrop,
  type ExportVideoFit,
  type OfflineVideoBufferRef,
  type VideoText,
} from 'react-native-sherpa-onnx/videobuffer';
import {
  createOfflineImageBufferFromFiles,
  exportOfflineImageBufferFrame,
  releasePipelineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import {
  configureCodecs,
  getCodecInfo,
  type CodecResource,
} from 'react-native-sherpa-onnx/codec';
import {
  createVideoPreviewPlayer,
  type VideoPreviewComposition,
  type VideoPreviewPlayer,
  type VideoPreviewRendererMode,
  type VideoPreviewStatus,
} from 'react-native-sherpa-onnx/videopreview';

/**
 * Automated preview runs for the renderer comparison (G6). A request file
 * `g6-preview/request.json` in the app's documents directory lists cases; the
 * Video preview screen plays each one in its view and writes
 * `g6-preview/result.json` after every case, then renames the request to
 * `request.done.json`.
 *
 * Each case logs `[G6-PREVIEW] measure <name>` when steady playback starts
 * and `[G6-PREVIEW] measured <name>` after `playMs`, so a host script can
 * read the display's own frame timing (SurfaceFlinger) for exactly that span.
 *
 * iOS: `<app container>/Documents/g6-preview/`. Android:
 * `/sdcard/Android/data/<package>/files/g6-preview/`.
 */

export const BENCH_DIR_NAME = 'g6-preview';

export function benchBaseDir(): string {
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  return `${base}/${BENCH_DIR_NAME}`;
}

export type BenchCase = {
  name: string;
  /** File name inside `g6-preview/in/`. */
  clip: string;
  renderer: VideoPreviewRendererMode;
  /** Played (and measured) for this long, from `startAtUs`. */
  playMs: number;
  /** Where playback starts (an exact seek), µs on the preview's timeline. */
  startAtUs?: number;
  /**
   * After playback: an exact seek to this time (µs from the clip's start), then
   * the picture stays for `holdMs` (default 4000) so a host script can take a
   * screenshot of the frame (`[G6-PREVIEW] hold <name>` marks it).
   */
  holdAtUs?: number;
  holdMs?: number;
  /** With `holdAtUs`: call `captureFrame` while the frame is held and record the outcome. */
  captureAtHold?: boolean;
  /** After playback: an exact seek here (µs from the clip's start), then the preview's frame against the export's. */
  parityAtUs?: number;
  /** Timeline thumbnails of the clip (count, longest side). */
  thumbnails?: { count: number; maxSide: number };
  /** E23: the picture's frame; the preview and the parity still use it. */
  canvas?: ExportVideoCanvas;
  fit?: ExportVideoFit;
  crop?: ExportVideoCrop;
  /**
   * E26: texts the preview draws; with `parityAtUs` the reference is the
   * export's composited still with the same texts, and both pictures are
   * written to `g6-preview/out/<name>.preview.png` / `.export.png`.
   */
  texts?: VideoText[];
  /** A composition to play instead of the clip (`renderer: 'auto'` then resolves to the compositor). */
  composition?: VideoPreviewComposition;
  /** E25: `'keepHdr'` shows an HDR clip as HDR where it can; the result's renderer stats say. */
  dynamicRange?: 'sdr' | 'keepHdr';
  /**
   * Codec slots for this case and the ones after it (`configureCodecs`), e.g.
   * `{ swVideoDecode: 2 }` so the parity still decodes while the preview holds
   * the only software slot (a 10-bit clip on a device without a Main10 decoder).
   */
  budgets?: Partial<Record<CodecResource, number>>;
};

export type BenchCaseResult = {
  name: string;
  ok: boolean;
  error?: string;
  /** Status when the measurement ended (key read by preview_latency.py). */
  snapshot?: VideoPreviewStatus;
  /** Frames presented / dropped during the measured span. */
  presented?: number;
  dropped?: number;
  measuredMs?: number;
  fps?: number;
  /** The frame held for a screenshot (`holdAtUs`): its position and the renderer that drew it. */
  hold?: { positionUs: number; rendererKind: string | null };
  /** `captureFrame` at the hold: the error it rejected with, or `captured` when it worked. */
  capture?: { captured: boolean; code?: string; message?: string };
  parity?: {
    previewFrame: number;
    exportFrame: number;
    psnrDb: number;
    maxError: number;
    meanError: number;
  };
  thumbnails?: {
    count: number;
    width: number;
    height: number;
    renderMs: number;
  };
  /**
   * E23: the picture's size (`videoSize`, from the status and `onVideoSizeChanged`)
   * against the canvas and the view the compositor drew into; `error` is the
   * relative difference of their aspects (0 = the view has the picture's aspect).
   */
  aspect?: {
    videoSize: { width: number; height: number } | null;
    onVideoSizeChanged: { width: number; height: number } | null;
    canvas: { width: number; height: number } | null;
    view: { width: number; height: number } | null;
    error: number | null;
  };
  /** Codec slots still in use once the case released everything ("resource:inUse/max"). */
  slotsAfter?: string[];
};

export async function benchRequestExists(): Promise<boolean> {
  try {
    return await exists(`${benchBaseDir()}/request.json`);
  } catch {
    return false;
  }
}

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

async function waitFor(
  player: VideoPreviewPlayer,
  pred: (s: VideoPreviewStatus) => boolean,
  timeoutMs: number
): Promise<VideoPreviewStatus> {
  const t0 = Date.now();
  for (;;) {
    const s = await player.getStatus();
    if (pred(s) || Date.now() - t0 > timeoutMs) return s;
    await sleep(100);
  }
}

/**
 * Runs one case. `show` puts the player into the screen's view (or null),
 * so the preview has a surface while it plays.
 */
async function runCase(
  c: BenchCase,
  dir: string,
  show: (p: VideoPreviewPlayer | null) => void
): Promise<BenchCaseResult> {
  const result: BenchCaseResult = { name: c.name, ok: false };
  let video: OfflineVideoBufferRef | null = null;
  let player: VideoPreviewPlayer | null = null;
  try {
    if (c.budgets) await configureCodecs({ budgets: c.budgets });
    video = await createOfflineVideoBufferFromFile({
      kind: 'fs',
      path: `${dir}/in/${c.clip}`,
    });
    let eventSize: { width: number; height: number } | null = null;
    player = await createVideoPreviewPlayer(video, {
      renderer: c.renderer,
      audio: { source: 'track', required: false },
      progressIntervalMs: 250,
      canvas: c.canvas,
      fit: c.fit,
      crop: c.crop,
      texts: c.texts,
      composition: c.composition,
      dynamicRange: c.dynamicRange,
      onVideoSizeChanged: (size) => {
        eventSize = size;
      },
    });
    show(player);
    // The view attaches and the first frame shows.
    await waitFor(
      player,
      (s) => s.videoAttached && s.stats.renderer != null,
      5000
    );
    if (c.startAtUs) {
      await player.seekTo(c.startAtUs, { mode: 'exact' });
    }
    await player.play();
    await sleep(800);
    const before = await player.getStatus();
    console.log(`[G6-PREVIEW] measure ${c.name}`);
    const t0 = Date.now();
    await sleep(c.playMs);
    const after = await player.getStatus();
    const measuredMs = Date.now() - t0;
    console.log(`[G6-PREVIEW] measured ${c.name}`);
    // A clip shorter than the measurement has ended by now.
    try {
      await player.pause();
    } catch (e) {
      if ((await player.getStatus()).state !== 'ended') throw e;
    }
    const rb = before.stats.renderer;
    const ra = after.stats.renderer;
    result.snapshot = after;
    result.measuredMs = measuredMs;
    {
      const cv = ra?.canvas ?? null;
      const vw = ra?.view ?? null;
      const ratio = (s: { width: number; height: number }) =>
        s.width / Math.max(1, s.height);
      result.aspect = {
        videoSize: after.videoSize,
        onVideoSizeChanged: eventSize,
        canvas: cv,
        view: vw,
        error:
          cv && vw && vw.height > 0
            ? Math.abs(ratio(vw) - ratio(cv)) / ratio(cv)
            : null,
      };
    }
    if (rb && ra) {
      result.presented = ra.framesPresented - rb.framesPresented;
      result.dropped = ra.framesDropped - rb.framesDropped;
      result.fps = (result.presented * 1000) / measuredMs;
    }
    if (c.holdAtUs !== undefined) {
      const at = (video.info.seekableStartUs ?? 0) + c.holdAtUs;
      await player.seekTo(at, { mode: 'exact' });
      await waitFor(player, (s) => s.state === 'paused', 3000);
      await sleep(300);
      const held = await player.getStatus();
      result.hold = {
        positionUs: held.positionUs,
        rendererKind: held.stats.renderer?.kind ?? null,
      };
      if (c.captureAtHold) {
        try {
          const cap = await player.captureFrame();
          result.capture = { captured: true };
          await releasePipelineImageBuffer(cap.image).catch(() => {});
        } catch (e) {
          const err = e as { code?: string; message?: string };
          result.capture = {
            captured: false,
            code: err.code,
            message: err.message,
          };
        }
      }
      console.log(`[G6-PREVIEW] hold ${c.name}`);
      await sleep(c.holdMs ?? 4000);
    }
    if (c.parityAtUs !== undefined && ra?.kind === 'compositor') {
      // Clip times on both sides: the preview's position and the still's.
      const atUs = (video.info.seekableStartUs ?? 0) + c.parityAtUs;
      await player.seekTo(atUs, { mode: 'exact' });
      await waitFor(player, (s) => s.state === 'paused', 3000);
      await sleep(300);
      // The export's frame at that time, full size (the still's rule). With
      // texts: the composited still of exportVideoFrame (thumbnails draw no texts).
      let still: {
        image: Awaited<ReturnType<typeof createOfflineImageBufferFromFiles>>;
        frame: number;
      };
      if (c.texts && c.texts.length > 0) {
        await mkdir(`${dir}/out`);
        const exportPng = `${dir}/out/${c.name}.export.png`;
        await unlink(exportPng).catch(() => {});
        const ref = await exportVideoFrame(
          video,
          atUs,
          { kind: 'fs', path: exportPng },
          {
            format: 'png',
            maxSide: 0,
            texts: c.texts,
            canvas: c.canvas,
            fit: c.fit,
            crop: c.crop,
          }
        );
        still = {
          image: await createOfflineImageBufferFromFiles(ref),
          frame: -1,
        };
      } else {
        const th = await renderVideoThumbnails(video, [atUs], {
          maxSide: 0,
          canvas: c.canvas,
          fit: c.fit,
          crop: c.crop,
        });
        still = {
          image: th.image,
          frame: th.frames[0]?.sourceFrameIndex ?? -1,
        };
      }
      try {
        const cap = await player.captureFrame({ compareTo: still.image });
        result.parity = {
          previewFrame: cap.sourceFrameIndex,
          exportFrame: still.frame,
          psnrDb: cap.difference?.psnrDb ?? 0,
          maxError: cap.difference?.maxError ?? 0,
          meanError: cap.difference?.meanError ?? 0,
        };
        if (c.texts && c.texts.length > 0) {
          const previewPng = `${dir}/out/${c.name}.preview.png`;
          await unlink(previewPng).catch(() => {});
          await exportOfflineImageBufferFrame(
            cap.image,
            0,
            { kind: 'fs', path: previewPng },
            { format: 'png' }
          );
        }
        await releasePipelineImageBuffer(cap.image).catch(() => {});
      } finally {
        await releasePipelineImageBuffer(still.image).catch(() => {});
      }
    }
    if (c.thumbnails) {
      const start = video.info.seekableStartUs ?? 0;
      const end = video.info.seekableEndUs ?? start;
      const n = Math.max(1, c.thumbnails.count);
      const times = Array.from({ length: n }, (_, i) =>
        Math.floor(start + ((end - start) * (i + 0.5)) / n)
      );
      const th = await renderVideoThumbnails(video, times, {
        maxSide: c.thumbnails.maxSide,
      });
      result.thumbnails = {
        count: th.frames.length,
        width: th.width,
        height: th.height,
        renderMs: th.renderMs,
      };
      await releasePipelineImageBuffer(th.image).catch(() => {});
    }
    result.ok = true;
  } catch (e) {
    result.error = e instanceof Error ? e.message : String(e);
  } finally {
    show(null);
    await sleep(300);
    if (player) await player.destroy().catch(() => {});
    if (video) await releasePipelineVideoBuffer(video).catch(() => {});
    // A slot still taken here is held by something that outlived the case.
    const info = await getCodecInfo().catch(() => null);
    result.slotsAfter = (info?.slots ?? [])
      .filter((sl) => sl.inUse > 0)
      .map((sl) => `${sl.resource}:${sl.inUse}/${sl.max}`);
  }
  return result;
}

export async function runPreviewBench(
  show: (p: VideoPreviewPlayer | null) => void,
  onProgress: (line: string) => void
): Promise<BenchCaseResult[]> {
  const dir = benchBaseDir();
  const request = JSON.parse(await readFile(`${dir}/request.json`, 'utf8')) as {
    cases: BenchCase[];
  };
  const cases = request.cases ?? [];
  await mkdir(dir);
  const results: BenchCaseResult[] = [];
  const write = (finished: boolean) =>
    writeFile(
      `${dir}/result.json`,
      JSON.stringify(
        { platform: Platform.OS, finished, total: cases.length, results },
        null,
        2
      ),
      'utf8'
    );
  await write(false);
  for (let i = 0; i < cases.length; i += 1) {
    const c = cases[i]!;
    onProgress(`case ${i + 1}/${cases.length} ${c.name}`);
    const r = await runCase(c, dir, show);
    results.push(r);
    await write(i === cases.length - 1);
    const rs = r.snapshot?.stats.renderer;
    console.log(
      `[G6-PREVIEW] ${i + 1}/${cases.length} ${c.name} ${
        r.ok ? 'ok' : 'FAIL'
      } ${
        r.ok
          ? `${rs?.kind} fps=${r.fps?.toFixed(1)} presented=${
              r.presented
            } dropped=${r.dropped} gpu=${rs?.gpuMsPerFrame} render=${
              rs?.renderMsPerFrame
            } ${rs?.decoders.map((d) => `${d.provider}/${d.path}`).join(',')}`
          : r.error
      }`
    );
  }
  await write(true);
  await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
    async () => {
      await unlink(`${dir}/request.done.json`).catch(() => {});
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`);
    }
  );
  console.log(`[G6-PREVIEW] finished ${cases.length} cases`);
  onProgress('finished');
  return results;
}
