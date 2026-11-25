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
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  createOfflineVideoBufferFromFile,
  exportVideo,
  exportVideoFrame,
  getExportOutputSize,
  getHdrExportSupport,
  releasePipelineVideoBuffer,
  type HdrExportSupport,
  type VideoColorOverride,
  type VideoDynamicRange,
  type ExportVideoCanvas,
  type ExportVideoCrop,
  type ExportVideoFit,
  type ExportVideoLayer,
  type ExportVideoOptions,
  type ExportVideoProgress,
  type ExportVideoReport,
  type ExportVideoSegment,
  type ExportVideoTextTrack,
  type VideoExportCodec,
  type VideoExportContainer,
  type VideoText,
} from 'react-native-sherpa-onnx/videobuffer';
import type { CodecPolicy } from 'react-native-sherpa-onnx/codec';
import { describeSystemPlayer } from '../fileio/systemPlayerProbe';
import { fileSourceFromBundledPath } from '../../utils/fileSourceFromUri';

/**
 * Automated export matrix. A request file `g5-matrix/request.json` in the
 * app's documents directory lists cases; the run writes
 * `g5-matrix/result.json` (after every case) and renames the request to
 * `request.done.json`.
 *
 * iOS: `<app container>/Documents/g5-matrix/` (DocumentDirectoryPath).
 * Android: `/sdcard/Android/data/<package>/files/g5-matrix/` (the app's
 * external files dir), writable with `adb push` without root.
 */

export const MATRIX_DIR_NAME = 'g5-matrix';

export function matrixBaseDir(): string {
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  return `${base}/${MATRIX_DIR_NAME}`;
}

export type MatrixOverlay = {
  /** File name inside `g5-matrix/in/`. */
  image: string;
  fromUs: number;
  toUs: number;
  x: number;
  y: number;
  w: number;
  h: number;
  opacity?: number;
};

/** E24: a source of a layer or segment, by file name inside `g5-matrix/in/`. */
export type MatrixSource = { video: string } | { image: string };

/** E24: a layer of a matrix case (its `source` a file name inside `in/`). */
export type MatrixLayer = Omit<ExportVideoLayer, 'source'> & {
  source: MatrixSource;
};

/** A segment of a matrix case: as `exportVideo`'s, with a source by file name. */
export type MatrixSegment =
  | (Omit<ExportVideoSegment, 'source'> & { source?: undefined })
  | {
      fromUs: number;
      toUs: number;
      source: { video: string };
      fit?: ExportVideoFit;
      crop?: ExportVideoCrop;
    }
  | {
      durationUs: number;
      source: { image: string };
      fit?: ExportVideoFit;
      crop?: ExportVideoCrop;
    };

export type MatrixCase = {
  name: string;
  /** File name inside `g5-matrix/in/`. */
  clip: string;
  format: VideoExportContainer;
  codec: VideoExportCodec;
  bitrate?: number;
  segments?: MatrixSegment[];
  fromUs?: number;
  toUs?: number;
  maxSide?: number;
  overlays?: MatrixOverlay[];
  /** E24 layers. */
  layers?: MatrixLayer[];
  /** E26 burned-in texts. */
  texts?: VideoText[];
  textTracks?: ExportVideoTextTrack[];
  audio?: 'track' | 'none';
  decodePolicy?: CodecPolicy;
  encodePolicy?: CodecPolicy;
  still?: { ptsUs: number };
  /** S4: after the export, list the tracks as the system player sees them. */
  probePlayer?: boolean;
  /** E23: the picture's frame, and how every clip segment meets it. */
  canvas?: ExportVideoCanvas;
  fit?: ExportVideoFit;
  crop?: ExportVideoCrop;
  /** E25: the clip's look (a LUT by file name inside `in/`, or a bundled asset path `asset:<path>`). */
  colorOverride?: VideoColorOverride;
  lut?: {
    file: string;
    strength?: number;
    inputSpace?: 'rec709' | 'appleLog' | 'linear' | 'source';
  };
  dynamicRange?: VideoDynamicRange;
  hdrFormat?: 'hlg' | 'pq';
  dolbyVision?: 'drop' | 'regenerate';
};

export type MatrixRequest = { cases: MatrixCase[] };

export type MatrixCaseResult = {
  name: string;
  ok: boolean;
  errorCode?: string;
  errorMessage?: string;
  file?: string;
  wallMs: number;
  report?: ExportVideoReport;
  phases: string[];
  stillFile?: string;
  stillError?: string;
  /** Readout lines of the system player (`probePlayer`). */
  systemPlayer?: string[];
  /** E23: `getExportOutputSize` of the case, taken before the export. */
  expectedSize?: { width: number; height: number };
};

export type MatrixProgress = {
  index: number;
  total: number;
  name: string;
  done: boolean;
};

export async function matrixRequestExists(): Promise<boolean> {
  try {
    return await exists(`${matrixBaseDir()}/request.json`);
  } catch {
    return false;
  }
}

function errorParts(e: unknown): { code?: string; message: string } {
  const message = e instanceof Error ? e.message : String(e);
  const raw = (e as { code?: unknown } | null)?.code;
  const code =
    typeof raw === 'string' && raw
      ? raw
      : /^([A-Z][A-Z0-9_]+):/.exec(message)?.[1];
  return { code, message };
}

async function runCase(c: MatrixCase, dir: string): Promise<MatrixCaseResult> {
  const startedAt = Date.now();
  const phases: string[] = [];
  const result: MatrixCaseResult = {
    name: c.name,
    ok: false,
    wallMs: 0,
    phases,
  };
  const outPath = `${dir}/out/${c.name}.${c.format}`;
  let video: Awaited<
    ReturnType<typeof createOfflineVideoBufferFromFile>
  > | null = null;
  try {
    const clip: FileSource = { kind: 'fs', path: `${dir}/in/${c.clip}` };
    video = await createOfflineVideoBufferFromFile(clip, {
      decodePolicy: c.decodePolicy,
    });
    const overlays = c.overlays?.map((o) => ({
      ...o,
      image: { kind: 'fs', path: `${dir}/in/${o.image}` } as FileSource,
    }));
    const fs = (name: string): FileSource => ({
      kind: 'fs',
      path: `${dir}/in/${name}`,
    });
    const source = (m: MatrixSource) =>
      'video' in m ? { video: fs(m.video) } : { image: fs(m.image) };
    const segments = c.segments?.map(
      (seg) =>
        (seg.source
          ? { ...seg, source: source(seg.source) }
          : seg) as ExportVideoSegment
    );
    const layers = c.layers?.map(
      (l) => ({ ...l, source: source(l.source) } as ExportVideoLayer)
    );
    // E25: a LUT from in/ or from the app bundle (`asset:test_videos/x.cube`).
    const lut = c.lut
      ? {
          source: c.lut.file.startsWith('asset:')
            ? fileSourceFromBundledPath(c.lut.file.slice('asset:'.length))
            : fs(c.lut.file),
          strength: c.lut.strength,
          inputSpace: c.lut.inputSpace,
        }
      : undefined;
    const maxSide = c.maxSide && c.maxSide > 0 ? c.maxSide : undefined;
    if (c.canvas || c.maxSide) {
      result.expectedSize = await getExportOutputSize(video, {
        maxSide,
        canvas: c.canvas,
      });
    }
    const options: ExportVideoOptions = {
      codec: c.codec,
      bitrate: c.bitrate,
      segments,
      layers,
      fromUs: c.fromUs,
      toUs: c.toUs,
      maxSide,
      canvas: c.canvas,
      fit: c.fit,
      crop: c.crop,
      overlays,
      texts: c.texts,
      textTracks: c.textTracks,
      colorOverride: c.colorOverride,
      lut,
      dynamicRange: c.dynamicRange,
      hdrFormat: c.hdrFormat,
      dolbyVision: c.dolbyVision,
      audio: c.audio ? { source: c.audio } : undefined,
      decodePolicy: c.decodePolicy,
      encodePolicy: c.encodePolicy,
      onProgress: (e: ExportVideoProgress) => {
        if (phases[phases.length - 1] !== e.phase) {
          phases.push(e.phase);
        }
      },
    };
    await unlink(outPath).catch(() => {});
    const exported = await exportVideo(
      video,
      { kind: 'fs', path: outPath },
      c.format,
      options
    );
    result.ok = true;
    result.file = exported.kind === 'fs' ? exported.path : exported.uri;
    result.report = exported.report;
    result.wallMs = Date.now() - startedAt;
    if (c.probePlayer) {
      try {
        result.systemPlayer = await describeSystemPlayer(outPath);
      } catch (e) {
        result.systemPlayer = [
          `system player failed: ${errorParts(e).message}`,
        ];
      }
    }
    if (c.still) {
      const stillPath = `${dir}/out/${c.name}.still.png`;
      try {
        await unlink(stillPath).catch(() => {});
        const still = await exportVideoFrame(
          video,
          c.still.ptsUs,
          { kind: 'fs', path: stillPath },
          {
            format: 'png',
            maxSide: options.maxSide,
            canvas: c.canvas,
            fit: c.fit,
            crop: c.crop,
            segments,
            layers,
            fromUs: c.fromUs,
            toUs: c.toUs,
            overlays,
            texts: c.texts,
            colorOverride: c.colorOverride,
            lut,
            decodePolicy: c.decodePolicy,
            encodePolicy: c.encodePolicy,
          }
        );
        result.stillFile = still.kind === 'fs' ? still.path : still.uri;
      } catch (e) {
        result.stillError = errorParts(e).message;
      }
    }
  } catch (e) {
    const { code, message } = errorParts(e);
    result.ok = false;
    result.errorCode = code;
    result.errorMessage = message;
  } finally {
    if (video) {
      await releasePipelineVideoBuffer(video).catch(() => {});
    }
  }
  result.wallMs = Date.now() - startedAt;
  return result;
}

/**
 * Runs `g5-matrix/request.json`. Writes `result.json` after every case and
 * renames the request to `request.done.json` at the end.
 */
export async function runExportMatrix(
  onProgress: (p: MatrixProgress) => void
): Promise<MatrixCaseResult[]> {
  const dir = matrixBaseDir();
  const request = JSON.parse(
    await readFile(`${dir}/request.json`, 'utf8')
  ) as MatrixRequest;
  const cases = request.cases ?? [];
  await mkdir(`${dir}/out`);
  const startedAt = new Date().toISOString();
  const results: MatrixCaseResult[] = [];
  // E25: what keep-HDR can write here (the colour matrix counts refusals by it).
  let hdrSupport: HdrExportSupport | undefined;
  try {
    hdrSupport = await getHdrExportSupport();
  } catch {
    hdrSupport = undefined;
  }
  const write = (finished: boolean) =>
    writeFile(
      `${dir}/result.json`,
      JSON.stringify(
        {
          platform: Platform.OS,
          startedAt,
          finished,
          total: cases.length,
          hdrSupport,
          results,
        },
        null,
        2
      ),
      'utf8'
    );
  await write(false);
  for (let i = 0; i < cases.length; i += 1) {
    const c = cases[i]!;
    onProgress({
      index: i + 1,
      total: cases.length,
      name: c.name,
      done: false,
    });
    const r = await runCase(c, dir);
    results.push(r);
    await write(i === cases.length - 1);
    console.log(
      `[G5-MATRIX] ${i + 1}/${cases.length} ${c.name} ${r.ok ? 'ok' : 'FAIL'} ${
        r.wallMs
      }ms${
        r.ok
          ? ` ${
              r.report
                ? `${r.report.width}x${r.report.height} ${r.report.frames}f ${r.report.renderer}`
                : 'no report'
            }`
          : ` ${r.errorCode ?? ''} ${r.errorMessage ?? ''}`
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
  onProgress({
    index: cases.length,
    total: cases.length,
    name: 'done',
    done: true,
  });
  console.log(`[G5-MATRIX] finished ${cases.length} cases`);
  return results;
}
