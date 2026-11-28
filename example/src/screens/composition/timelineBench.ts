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

/**
 * Automated timeline run (S3). A request file `s3-timeline/request.json` in
 * the app's documents directory starts the Composition screen's timeline strip
 * on a project file in `s3-timeline/in/`; the run writes
 * `s3-timeline/result.json` and renames the request to `request.done.json`.
 *
 * The run logs phase markers (`[S3] loading begin|end`, `[S3] steady
 * begin|end`) so a host script can read the display's own frame statistics
 * (`gfxinfo`, SurfaceFlinger) and the process memory for exactly those spans.
 *
 * iOS: `<app container>/Documents/s3-timeline/`. Android:
 * `/sdcard/Android/data/<package>/files/s3-timeline/`.
 */
export const TIMELINE_DIR_NAME = 's3-timeline';

export function timelineBaseDir(): string {
  const base =
    Platform.OS === 'android' ? ExternalDirectoryPath : DocumentDirectoryPath;
  return `${base}/${TIMELINE_DIR_NAME}`;
}

export type TimelineRequest = {
  /** File name inside `s3-timeline/in/`. */
  clip: string;
  /** Scroll speed of the auto-scroll (dp per second, bouncing at the ends). */
  scrollDpPerSec: number;
  /** How long the steady phase (everything loaded) is measured (ms). */
  steadyMs: number;
  /** What the tiles draw: both (default), only thumbnails, only the waveform or nothing. */
  draw: 'both' | 'thumbs' | 'peaks' | 'none';
  /** The waveform: drawn natively into images (default) or as Skia paths. */
  waveRenderer: 'image' | 'skia';
};

export async function timelineRequestExists(): Promise<boolean> {
  try {
    return await exists(`${timelineBaseDir()}/request.json`);
  } catch {
    return false;
  }
}

export async function readTimelineRequest(): Promise<TimelineRequest> {
  const raw = JSON.parse(
    await readFile(`${timelineBaseDir()}/request.json`, 'utf8')
  ) as Partial<TimelineRequest>;
  return {
    clip: raw.clip ?? 'timeline_10min.mp4',
    scrollDpPerSec: raw.scrollDpPerSec ?? 600,
    steadyMs: raw.steadyMs ?? 15000,
    draw: raw.draw ?? 'both',
    waveRenderer: raw.waveRenderer ?? 'image',
  };
}

export async function writeTimelineResult(result: unknown): Promise<void> {
  const dir = timelineBaseDir();
  await mkdir(dir);
  await writeFile(
    `${dir}/result.json`,
    JSON.stringify({ platform: Platform.OS, ...(result as object) }, null, 2),
    'utf8'
  );
}

export async function finishTimelineRequest(): Promise<void> {
  const dir = timelineBaseDir();
  await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
    async () => {
      await unlink(`${dir}/request.done.json`).catch(() => {});
      await moveFile(`${dir}/request.json`, `${dir}/request.done.json`).catch(
        () => {}
      );
    }
  );
}
