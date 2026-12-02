import { AppState, Platform } from 'react-native';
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
  createOfflineAudioBufferFromVideo,
  createOfflineVideoBufferFromFile,
  exportVideoFrame,
  releasePipelineVideoBuffer,
} from 'react-native-sherpa-onnx/videobuffer';
import { releasePipelineAudioBuffer } from 'react-native-sherpa-onnx/audiobuffer';
import { createPcmPlayer } from 'react-native-sherpa-onnx/pcm';
import {
  createOfflineImageBufferFromFiles,
  exportOfflineImageBufferFrame,
  releasePipelineImageBuffer,
} from 'react-native-sherpa-onnx/imagebuffer';
import {
  createVideoPreviewPlayer,
  type VideoPreviewComposition,
  type VideoPreviewPlayer,
  type VideoPreviewStatus,
} from 'react-native-sherpa-onnx/videopreview';
import { computeAudioPeaks } from 'react-native-sherpa-onnx/audiopeaks';
import { createAudioMixer } from 'react-native-sherpa-onnx/audiomix';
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
  /** Picture parity: the preview's frame against exportVideoFrame of the same composition at chosen output times. */
  parityChecks?: boolean;
  /** A clip file pushed next to the request (instead of the bundled asset). */
  clipFile?: string;
  /** Overlay swap while playing and sound-kept updates (see `runUpdateChecks`). */
  updateChecks?: boolean;
  /** A stereo AAC clip pushed next to the request: its peaks are computed and logged (`[P5-SYNC] peaks ...`). */
  peaksClip?: string;
  /**
   * The plain clip's end when its sound is shorter than its picture (`clipFile`,
   * preset `clip`): pause and play after the sound has ended, then seeks after
   * the end (see `runTailChecks`).
   */
  tailChecks?: boolean;
  /**
   * The PCM player on the clip's sound: a paused start at `startAtUs`, play,
   * the position events, `seekTo(positionUs)`, `getStatus()` and the destroyed
   * state (`[P5-SYNC] pcm ...`), before the preview run.
   */
  pcmChecks?: boolean;
  /**
   * The preview's `pauseOnBackground` (default false: it keeps playing); with
   * `soundBackground` the app pauses the player as it goes to the background.
   */
  pauseOnBackground?: boolean;
  /**
   * The background check: a seek to the position (`seekBy(0)`) as the app
   * leaves the foreground (`inactive` and `background`), so a seek runs while
   * the app goes to the background. The app states are in the result.
   */
  seekOnBackground?: boolean;
  /** Play when the app is active again (with `pauseOnBackground: true`). */
  playOnActive?: boolean;
  /**
   * A sound player instead of the preview, for the background check: `pcm`
   * plays the clip's sound (started over at its end), `mix` an audio mixer of
   * the clip's sound eight times in a row, for `durationMs`; their state and
   * position every `logEveryMs` in `series`, the app states in `appStates`.
   */
  soundBackground?: 'pcm' | 'mix';
};

/** `computeAudioPeaks` of a pushed clip: bucket count, start and frames per request, logged for the checker. */
async function runPeaksCheck(dir: string, file: string): Promise<void> {
  const clip = await createOfflineVideoBufferFromFile({
    kind: 'fs',
    path: `${dir}/${file}`,
  });
  try {
    // The video's audio track (the extractor) and the same file as a plain audio
    // file (the file decoder), which must agree.
    for (const [label, source] of [
      ['video', { video: clip }],
      ['file', { file: { kind: 'fs', path: `${dir}/${file}` } }],
    ] as const) {
      for (const o of [
        { buckets: 200, channels: 2 as const },
        { bucketUs: 50_000, channels: 2 as const },
        { bucketUs: 50_000, channels: 1 as const },
      ]) {
        const p = await computeAudioPeaks(source, o);
        console.log(
          `[P5-SYNC] peaks ${label} ${JSON.stringify(o)} buckets=${
            p.bucketCount
          } ` +
            `bucketUs=${p.bucketUs} channels=${p.channels} startUs=${p.startUs} ` +
            `durationUs=${p.durationUs} frames=${p.decodedFrames}`
        );
        await p.destroy();
      }
    }
  } finally {
    await releasePipelineVideoBuffer(clip).catch(() => {});
  }
}

type ParityLine = {
  name: string;
  tUs: number;
  psnrDb: number;
  maxError: number;
  meanError: number;
  sameFrame: boolean;
};

/** Output times of the `parity` preset: inside a segment, on the overlay, in the blank, after the seam. */
const PARITY_TIMES: { name: string; tUs: number }[] = [
  { name: 'inside a segment', tUs: 1_000_000 },
  { name: 'on the overlay, in a segment', tUs: 1_900_000 },
  { name: 'in the blank, on the overlay', tUs: 2_200_000 },
  { name: 'right after the blank (first frame)', tUs: 2_500_000 },
  { name: 'after the blank, overlay ending', tUs: 2_900_000 },
  { name: 'after the backwards seam', tUs: 4_550_000 },
];

/**
 * `updateComposition` while playing with the sound kept (the preset's track or
 * its mix plan): an overlay swap, a moved overlay, a longer blank. The sound
 * must not restart (the position runs on, no underrun) and the picture must
 * follow.
 */
async function runUpdateChecks(
  player: VideoPreviewPlayer,
  video: Awaited<ReturnType<typeof createOfflineVideoBufferFromFile>>,
  preset: PreviewPresetId,
  log: (l: FunctionLine) => void
): Promise<void> {
  const snap = () => player.getStatus();
  const step = async (
    name: string,
    c: ReturnType<typeof buildPreviewComposition>,
    wantOverlays: number,
    wantLonger: boolean
  ) => {
    const before = await snap();
    await player.updateComposition(c);
    await sleep(1000);
    const after = await snap();
    const ranUs = after.positionUs - before.positionUs;
    const okPos = ranUs > 700_000 && ranUs < 1_700_000;
    const okUnder = after.stats.audioUnderruns === before.stats.audioUnderruns;
    const okOv = (after.composition?.overlays ?? -1) === wantOverlays;
    const okDur =
      !wantLonger ||
      (after.composition?.durationUs ?? 0) >
        (before.composition?.durationUs ?? 0) + 400_000;
    const okSound = after.composition?.audio === before.composition?.audio;
    const ok =
      after.state === 'playing' && okPos && okUnder && okOv && okDur && okSound;
    log({
      step: name,
      ok,
      detail: `state ${after.state}, position +${logMs(
        ranUs
      )} ms in 1000, underruns ${before.stats.audioUnderruns}->${
        after.stats.audioUnderruns
      }, overlays ${after.composition?.overlays}, duration ${logMs(
        before.composition?.durationUs
      )}->${logMs(after.composition?.durationUs)}, sound ${
        before.composition?.audio
      }->${after.composition?.audio}`,
    });
  };
  await player.seekTo(0, { mode: 'exact' });
  await player.play();
  await sleep(1500);
  try {
    await step(
      'overlay added while playing',
      buildPreviewComposition(preset, video, 60_000, 0.5e6, {
        x: 0.05,
        y: 0.05,
      }),
      1,
      false
    );
    await step(
      'overlay swapped (moved) while playing',
      buildPreviewComposition(preset, video, 60_000, 0.5e6, { x: 0.6, y: 0.6 }),
      1,
      false
    );
    await step(
      'longer blank with the sound kept',
      buildPreviewComposition(preset, video, 60_000, 1.0e6, { x: 0.6, y: 0.6 }),
      1,
      true
    );
    await step(
      'overlay removed, blank back',
      buildPreviewComposition(preset, video),
      0,
      false
    );
  } catch (e) {
    log({
      step: 'update',
      ok: false,
      detail: e instanceof Error ? e.message : String(e),
    });
  }
}

async function runParityChecks(
  player: VideoPreviewPlayer,
  video: Awaited<ReturnType<typeof createOfflineVideoBufferFromFile>>,
  composition: VideoPreviewComposition,
  log: (l: ParityLine) => void
): Promise<void> {
  for (const c of PARITY_TIMES) {
    const sr = await player.seekTo(c.tUs, { mode: 'exact' });
    console.log(
      `[P5-SYNC] parity seek ${c.name}: ${sr.status} requested ${logMs(
        sr.requestedUs
      )} actual ${logMs(sr.actualUs)}`
    );
    for (let i = 0; i < 40; i += 1) {
      const s = await player.getStatus();
      if (s.state === 'paused' && (s.stats.renderer?.framesPresented ?? 0) > 0)
        break;
      await sleep(100);
    }
    await sleep(700);
    const ps = await player.getStatus();
    console.log(
      `[P5-SYNC] parity state ${ps.state} position ${logMs(
        ps.positionUs
      )} presented ${ps.stats.renderer?.framesPresented} dropped ${
        ps.stats.renderer?.framesDropped
      } pieces ${ps.composition?.pieces} duration ${logMs(
        ps.composition?.durationUs
      )}`
    );
    const dest = {
      kind: 'app' as const,
      base: 'cache' as const,
      path: `SherpaOnnxComposition/parity-ref-${Date.now()}.png`,
    };
    const ref = await exportVideoFrame(video, c.tUs, dest, {
      format: 'png',
      maxSide: 0,
      segments: composition.segments,
      overlays: composition.overlays,
      layers: composition.layers,
    });
    const image = await createOfflineImageBufferFromFiles(ref);
    try {
      // A frame that was not presented yet at the first read shows as a mismatch
      // (a stale picture): read again once and report both, the last one counts.
      let cap = await player.captureFrame({ compareTo: image });
      const first = cap.difference;
      if (first && first.maxError > 1) {
        console.log(
          `[P5-SYNC] parity ${c.name} first read psnr=${first.psnrDb.toFixed(
            2
          )} max=${first.maxError} shown frame at ${logMs(
            cap.outputPtsUs
          )} ms (source ${logMs(cap.sourcePtsUs)} ms; read again)`
        );
        await releasePipelineImageBuffer(cap.image).catch(() => {});
        await sleep(800);
        cap = await player.captureFrame({ compareTo: image });
      }
      try {
        const d = cap.difference;
        if (d && d.maxError > 1) {
          // Keep both pictures of a mismatch next to the result for a look.
          for (const [tag, id] of [
            ['preview', cap.image],
            ['export', image],
          ] as const) {
            await exportOfflineImageBufferFrame(
              id,
              0,
              {
                kind: 'fs',
                path: `${syncBaseDir()}/parity-${c.tUs}-${tag}.png`,
              },
              { format: 'png' }
            ).catch(() => {});
          }
        }
        console.log(
          `[P5-SYNC] parity ${c.name} shown frame at ${logMs(
            cap.outputPtsUs
          )} ms (source ${logMs(cap.sourcePtsUs)} ms)`
        );
        log({
          name: c.name,
          tUs: c.tUs,
          psnrDb: d?.psnrDb ?? 0,
          maxError: d?.maxError ?? -1,
          meanError: d?.meanError ?? 0,
          sameFrame: true,
        });
      } finally {
        await releasePipelineImageBuffer(cap.image).catch(() => {});
      }
    } finally {
      await releasePipelineImageBuffer(image).catch(() => {});
      if (ref.kind === 'fs') await unlink(ref.path).catch(() => {});
    }
  }
}

type FunctionLine = { step: string; ok: boolean; detail: string };

/** The PCM player's times are microseconds: start, play, position events, seek, status, destroy. */
async function runPcmChecks(
  video: Awaited<ReturnType<typeof createOfflineVideoBufferFromFile>>,
  log: (l: FunctionLine) => void
): Promise<void> {
  const { audio } = await createOfflineAudioBufferFromVideo(video);
  const positions: number[] = [];
  const player = await createPcmPlayer(audio, {
    startAtUs: 500_000,
    autoplay: false,
    onPosition: (e) => positions.push(e.positionUs),
  });
  const check = (step: string, ok: boolean, detail: string) =>
    log({ step, ok, detail });
  try {
    let s = await player.getStatus();
    check(
      'created paused at startAtUs 500000',
      s.state === 'paused' && Math.abs(s.positionUs - 500_000) < 50_000,
      `${s.state} at ${s.positionUs} us`
    );
    await player.resume();
    await sleep(1000);
    s = await player.getStatus();
    check(
      'plays on from the start (about 1500000 after 1 s)',
      s.state === 'playing' &&
        s.positionUs > 1_100_000 &&
        s.positionUs < 2_200_000,
      `${s.state} at ${s.positionUs} us`
    );
    check(
      'position events in microseconds',
      positions.length > 0 &&
        positions.every((u) => u >= 400_000 && u < 2_500_000),
      `${positions.length} events, first ${positions[0]} last ${
        positions[positions.length - 1]
      } us`
    );
    await player.pause();
    await player.seekTo(3_000_000);
    await sleep(200);
    s = await player.getStatus();
    check(
      'seekTo(3000000) while paused',
      s.state === 'paused' && Math.abs(s.positionUs - 3_000_000) < 50_000,
      `${s.state} at ${s.positionUs} us`
    );
    await player.destroy();
    try {
      await player.getStatus();
      check('a destroyed player rejects', false, 'getStatus resolved');
    } catch (e) {
      const code = (e as { code?: string }).code;
      check(
        'a destroyed player rejects',
        code === 'PCM_PLAYER_DESTROYED',
        `${code}`
      );
    }
  } finally {
    await player.destroy().catch(() => {});
    await releasePipelineAudioBuffer(audio).catch(() => {});
  }
}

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
  const snap = () => player.getStatus();
  await check('plays', async () => {
    await player.play();
    await sleep(1500);
    const s = await snap();
    return s.state === 'playing' && s.positionUs > 400_000
      ? true
      : `${s.state} ${logMs(s.positionUs)}`;
  });
  await check('pause holds the position', async () => {
    await player.pause();
    const a = await snap();
    await sleep(800);
    const b = await snap();
    return b.state === 'paused' &&
      Math.abs(b.positionUs - a.positionUs) < 50_000
      ? true
      : `${b.state} ${logMs(a.positionUs)} -> ${logMs(b.positionUs)}`;
  });
  await check('seek into the blank (2.4 s)', async () => {
    const r = await player.seekTo(2_400_000, { mode: 'exact' });
    await sleep(500);
    const s = await snap();
    return s.state === 'paused' &&
      s.positionUs >= 2_300_000 &&
      s.positionUs <= 2_500_000
      ? true
      : `${s.state} ${logMs(s.positionUs)} (${r.status})`;
  });
  await check('step crosses the blank', async () => {
    const a = await snap();
    await player.stepFrame(1);
    await sleep(400);
    const b = await snap();
    return b.positionUs > a.positionUs && b.positionUs - a.positionUs < 100_000
      ? true
      : `${logMs(a.positionUs)} -> ${logMs(b.positionUs)}`;
  });
  await check('play across a seam (from 1.7 s)', async () => {
    await player.seekTo(1_700_000, { mode: 'exact' });
    await player.play();
    await sleep(2200);
    const s = await snap();
    return s.state === 'playing' &&
      s.positionUs > 3_500_000 &&
      s.stats.audioUnderruns === 0
      ? true
      : `${s.state} ${logMs(s.positionUs)} underruns ${s.stats.audioUnderruns}`;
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
      (after.composition?.durationUs ?? 0) > composition.durationUs + 400_000
      ? true
      : `${after.state} ${logMs(composition.durationUs)} -> ${logMs(
          after.composition?.durationUs
        )}`;
  });
  await check('plays to the end', async () => {
    const s0 = await snap();
    await player.seekTo((s0.durationUs ?? 0) - 400_000, { mode: 'exact' });
    // A seek made while playing settles when its frame is shown and the
    // preview plays on: `play()` is only legal from ready or paused.
    if ((await snap()).state !== 'playing') await player.play();
    await sleep(1500);
    const s = await snap();
    return s.state === 'ended' ? true : `${s.state} ${logMs(s.positionUs)}`;
  });
}

/**
 * The clip's tail: the part after its sound has ended (the picture runs on).
 * Pause and play there, play to the end, then seek after the end: the player
 * must keep its position, end, and play again with sound, without underruns.
 */
async function runTailChecks(
  player: VideoPreviewPlayer,
  soundUs: number,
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
    // The A/V readout after each step: which step a large offset came from.
    const sy = (await player.getStatus()).stats.sync;
    console.log(
      `[P5-SYNC] tail sync after "${step}": max=${
        sy?.maxAbsMs?.toFixed(1) ?? '-'
      } mean=${sy?.meanMs?.toFixed(1) ?? '-'} frames=${sy?.frames ?? 0}`
    );
  };
  const snap = () => player.getStatus();
  /** The snapshot once `cond` holds (checked every 100 ms), or the last one after `ms`. */
  const until = async (
    cond: (s: Awaited<ReturnType<typeof snap>>) => boolean,
    ms: number
  ) => {
    const end = Date.now() + ms;
    let s = await snap();
    while (!cond(s) && Date.now() < end) {
      await sleep(100);
      s = await snap();
    }
    return s;
  };
  /** The A/V offset of the last second (audio minus picture), for the log. */
  const av = (s: Awaited<ReturnType<typeof snap>>) =>
    s.stats.sync ? ` av ${s.stats.sync.offsetMs.toFixed(1)} ms` : '';
  const s0 = await snap();
  const durationUs = s0.durationUs ?? 0;
  const u0 = s0.stats.audioUnderruns;
  log({
    step: 'clip',
    ok: soundUs > 0 && soundUs < durationUs,
    detail: `picture ${logMs(durationUs)} ms, sound ${logMs(soundUs)} ms`,
  });
  await check('play into the tail', async () => {
    await player.seekTo(soundUs - 700_000, { mode: 'exact' });
    await player.play();
    const s = await until(
      (x) => x.positionUs > soundUs + 200_000 || x.state === 'ended',
      4000
    );
    return s.state === 'playing' && s.positionUs > soundUs
      ? true
      : `${s.state} ${logMs(s.positionUs)} (sound ends at ${logMs(soundUs)})`;
  });
  await check('pause in the tail holds the position', async () => {
    await player.pause();
    const a = await snap();
    await sleep(600);
    const b = await snap();
    return b.state === 'paused' &&
      Math.abs(b.positionUs - a.positionUs) < 50_000 &&
      a.positionUs > soundUs
      ? true
      : `${b.state} ${logMs(a.positionUs)} -> ${logMs(b.positionUs)}`;
  });
  await check('play in the tail runs to the end', async () => {
    await player.play();
    const s = await until((x) => x.state === 'ended', 4000);
    return s.state === 'ended' && s.stats.audioUnderruns === u0
      ? true
      : `${s.state} ${logMs(s.positionUs)} underruns ${u0}->${
          s.stats.audioUnderruns
        }`;
  });
  await check('seek after the end, then play with sound', async () => {
    const r = await player.seekTo(soundUs / 2, { mode: 'exact' });
    await player.play();
    await until((x) => x.positionUs > soundUs / 2 + 1_500_000, 4000);
    await sleep(1000); // a second of steady playback for the A/V readout
    const s = await snap();
    const off = s.stats.sync?.offsetMs ?? 0;
    return s.state === 'playing' &&
      s.positionUs > soundUs / 2 + 1_500_000 &&
      s.stats.audioUnderruns === u0 &&
      Math.abs(off) < 45
      ? true
      : `${s.state} ${logMs(s.positionUs)} (${r.status}) underruns ${u0}->${
          s.stats.audioUnderruns
        }${av(s)}`;
  });
  await check('seek past the end', async () => {
    await player.pause();
    const r = await player.seekTo(durationUs + 2_000_000, { mode: 'exact' });
    const s = await until((x) => x.positionUs >= durationUs - 100_000, 2000);
    return s.positionUs <= durationUs && s.positionUs >= durationUs - 100_000
      ? true
      : `${s.state} ${logMs(s.positionUs)} of ${logMs(durationUs)} (${
          r.status
        })`;
  });
  await check('play after the seek past the end restarts', async () => {
    await player.seekTo(1_000_000, { mode: 'exact' });
    await player.play();
    await until((x) => x.positionUs > 2_500_000, 4000);
    await sleep(1000);
    const s = await snap();
    const off = s.stats.sync?.offsetMs ?? 0;
    return s.state === 'playing' &&
      s.positionUs > 2_500_000 &&
      s.stats.audioUnderruns === u0 &&
      Math.abs(off) < 45
      ? true
      : `${s.state} ${logMs(s.positionUs)} underruns ${u0}->${
          s.stats.audioUnderruns
        }${av(s)}`;
  });
  await player.pause();
}

export async function syncRequestExists(): Promise<boolean> {
  try {
    return await exists(`${syncBaseDir()}/request.json`);
  } catch {
    return false;
  }
}

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

/** A timeline value (µs) in ms, as the log lines print it. */
// A source pts of -1 (a blank, a frame of another source) stays -1.
const logMs = (us: number | null | undefined) =>
  us == null || us < 0 ? `${us}` : `${us / 1000}`;

type SeriesPoint = {
  tSec: number;
  state: string;
  /** The preview's position (µs) in ms, as the result has always held it. */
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

function point(tSec: number, s: VideoPreviewStatus): SeriesPoint {
  const sy = s.stats.sync;
  const r = s.stats.renderer;
  return {
    tSec,
    state: s.state,
    positionMs: s.positionUs / 1000,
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
        `${d.source ?? 0}:${d.provider}/${d.path}${d.tier ? `/${d.tier}` : ''}`
    ),
  };
}

/** A sound player across the app's background (`soundBackground`); writes the result. */
async function runSoundBackground(
  dir: string,
  req: SyncRequest,
  requestPath: string
): Promise<void> {
  const durationMs = req.durationMs ?? 45_000;
  const every = req.logEveryMs ?? 1000;
  const series: { tSec: number; state: string; positionMs: number }[] = [];
  const appStates: { tSec: number; state: string }[] = [];
  let error: string | undefined;
  const t0 = Date.now();
  // With `pauseOnBackground` / `playOnActive` the app pauses the player when it
  // goes to the background and plays it again when it is active.
  let pause: () => Promise<unknown> = async () => {};
  let play: () => Promise<unknown> = async () => {};
  const sub = AppState.addEventListener('change', (state) => {
    appStates.push({ tSec: (Date.now() - t0) / 1000, state });
    if (req.pauseOnBackground && state === 'background')
      pause().catch(() => {});
    if (req.playOnActive && state === 'active') play().catch(() => {});
  });
  try {
    const video = await createOfflineVideoBufferFromFile(
      fileSourceFromBundledPath(CLAP_CLIP)
    );
    const { audio } = await createOfflineAudioBufferFromVideo(video);
    let status: () => Promise<{ state: string; positionUs: number }>;
    let destroy: () => Promise<void>;
    if (req.soundBackground === 'mix') {
      const clipUs = Math.max(
        1,
        (video.info.seekableEndUs ?? 0) - (video.info.seekableStartUs ?? 0)
      );
      const mixer = await createAudioMixer({
        clips: Array.from({ length: 8 }, (_, i) => ({
          id: `clip${i}`,
          source: { buffer: audio },
          startUs: i * clipUs,
        })),
      });
      await mixer.play();
      status = () => mixer.getStatus();
      destroy = () => mixer.destroy();
      pause = () => mixer.pause();
      play = () => mixer.play();
    } else {
      let restart: () => void = () => {};
      const pcm = await createPcmPlayer(audio, { onEnded: () => restart() });
      // Started over at its end (iOS: restart() after the end leaves the
      // player paused, so the resume follows it).
      restart = () => {
        pcm
          .restart()
          .then(() => pcm.resume())
          .catch(() => {});
      };
      status = () => pcm.getStatus();
      destroy = () => pcm.destroy();
      pause = () => pcm.pause();
      play = () => pcm.resume();
    }
    try {
      for (;;) {
        await sleep(every);
        const s = await status();
        const t = (Date.now() - t0) / 1000;
        series.push({
          tSec: t,
          state: s.state,
          positionMs: s.positionUs / 1000,
        });
        console.log(
          `[P5-SYNC] ${req.soundBackground} t=${t.toFixed(0)} state=${
            s.state
          } pos=${s.positionUs}`
        );
        if (Date.now() - t0 >= durationMs) break;
      }
    } finally {
      await destroy().catch(() => {});
      await releasePipelineAudioBuffer(audio).catch(() => {});
      await releasePipelineVideoBuffer(video).catch(() => {});
    }
  } catch (e) {
    error = e instanceof Error ? e.message : String(e);
  } finally {
    sub.remove();
  }
  await writeFile(
    `${dir}/result.json`,
    JSON.stringify(
      { preset: req.soundBackground, durationMs, error, appStates, series },
      null,
      1
    ),
    'utf8'
  );
  await unlink(`${dir}/request.done.json`).catch(() => {});
  await moveFile(requestPath, `${dir}/request.done.json`).catch(() => {});
  console.log('[P5-SYNC] finished');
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
  if (req.soundBackground) {
    await runSoundBackground(dir, req, requestPath);
    return;
  }
  const preset = req.preset ?? 'bed';
  const durationMs = req.durationMs ?? 600_000;
  const every = req.logEveryMs ?? 10_000;
  const series: SeriesPoint[] = [];
  const functionLines: FunctionLine[] = [];
  const parityLines: ParityLine[] = [];
  const appStates: { tSec: number; state: string }[] = [];
  let appStateSub: { remove: () => void } | undefined;
  let error: string | undefined;
  let video: Awaited<
    ReturnType<typeof createOfflineVideoBufferFromFile>
  > | null = null;
  let player: VideoPreviewPlayer | null = null;
  try {
    if (req.peaksClip) await runPeaksCheck(dir, req.peaksClip);
    const inFile = (name: string): FileSource => ({
      kind: 'fs',
      path: `${dir}/in/${name}`,
    });
    video = await createOfflineVideoBufferFromFile(
      preset === 'layers' && req.clip
        ? inFile(req.clip)
        : req.clipFile
        ? { kind: 'fs', path: `${dir}/${req.clipFile}` }
        : fileSourceFromBundledPath(CLAP_CLIP)
    );
    if (req.pcmChecks) {
      await runPcmChecks(video, (l) => {
        functionLines.push(l);
        console.log(
          `[P5-SYNC] pcm ${l.ok ? 'ok  ' : 'FAIL'} ${l.step}: ${l.detail}`
        );
      });
    }
    const clipUs = Math.max(
      1,
      (video.info.seekableEndUs ?? 0) - (video.info.seekableStartUs ?? 0)
    );
    const composition =
      preset === 'clip'
        ? undefined
        : preset === 'layers'
        ? buildLayersComposition(clipUs, (req.layerClips ?? []).map(inFile))
        : buildPreviewComposition(preset, video, durationMs + 5_000);
    // The checks read frames back and update the composition: the compositor,
    // also for the plain clip (`auto` would pick the platform renderer there).
    player = await createVideoPreviewPlayer(video, {
      renderer: 'compositor',
      loop:
        preset !== 'long' &&
        !req.functionChecks &&
        !req.parityChecks &&
        !req.updateChecks &&
        !req.tailChecks,
      pauseOnBackground: req.pauseOnBackground ?? false,
      composition,
    });
    show(player);
    for (let i = 0; i < 50; i += 1) {
      const s = await player.getStatus();
      if (s.videoAttached && s.stats.renderer != null) break;
      await sleep(100);
    }
    // The checks below drive the player themselves; the run's own play follows them.
    if (
      !(
        req.parityChecks ||
        req.updateChecks ||
        req.functionChecks ||
        req.tailChecks
      )
    ) {
      await player.play();
    }
    if (req.parityChecks) {
      player.addListener('stateChanged', (e) =>
        console.log(
          `[P5-SYNC] state ${e.previousState} -> ${e.state} at ${logMs(
            e.positionUs
          )} ms`
        )
      );
      await runParityChecks(
        player,
        video,
        composition ??
          buildPreviewComposition(preset, video, durationMs + 5_000),
        (l) => {
          parityLines.push(l);
          console.log(
            `[P5-SYNC] parity ${l.name} t=${l.tUs} psnr=${l.psnrDb.toFixed(
              2
            )} max=${l.maxError} mean=${l.meanError.toFixed(3)}`
          );
        }
      );
    }
    if (req.updateChecks) {
      await runUpdateChecks(player, video, preset, (l) => {
        functionLines.push(l);
        console.log(
          `[P5-SYNC] upd ${l.ok ? 'ok  ' : 'FAIL'} ${l.step}: ${l.detail}`
        );
      });
    }
    if (req.tailChecks) {
      const soundUs = video.info.audio?.durationUs ?? 0;
      await runTailChecks(player, soundUs, (l) => {
        functionLines.push(l);
        console.log(
          `[P5-SYNC] tail ${l.ok ? 'ok  ' : 'FAIL'} ${l.step}: ${l.detail}`
        );
      });
    }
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
    const live = player;
    appStateSub = AppState.addEventListener('change', (state) => {
      const t = (Date.now() - t0) / 1000;
      appStates.push({ tSec: t, state });
      console.log(`[P5-SYNC] app ${state} at ${t.toFixed(1)} s`);
      if (req.seekOnBackground && state !== 'active') {
        live.seekBy(0).catch(() => {});
      }
      if (req.playOnActive && state === 'active') {
        live.play().catch(() => {});
      }
    });
    for (;;) {
      await sleep(every);
      const t = (Date.now() - t0) / 1000;
      const s = await player.getStatus();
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
    appStateSub?.remove();
    show(null);
    await player?.destroy().catch(() => {});
    if (video) await releasePipelineVideoBuffer(video).catch(() => {});
  }
  try {
    await mkdir(dir);
  } catch {
    // exists
  }
  await writeFile(
    `${dir}/result.json`,
    JSON.stringify(
      {
        preset,
        durationMs,
        error,
        functionLines,
        parityLines,
        appStates,
        series,
      },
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
