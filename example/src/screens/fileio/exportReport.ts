import { Image } from 'react-native';
import { unlink } from '@dr.pogodin/react-native-fs';
import {
  exportVideoFrame,
  type ExportVideoReport,
  type OfflineVideoBufferIdSource,
} from 'react-native-sherpa-onnx/videobuffer';

/** Readouts of an `exportVideo` report, shared by File I/O and Composition. */

const PRIMARIES: Record<number, string> = {
  1: 'bt709',
  4: 'bt470m',
  5: 'bt470bg',
  6: 'smpte170m',
  7: 'smpte240m',
  8: 'film',
  9: 'bt2020',
  10: 'smpte428',
  11: 'smpte431',
  12: 'smpte432',
  22: 'ebu3213',
};
const TRANSFER: Record<number, string> = {
  1: 'bt709',
  4: 'gamma22',
  5: 'gamma28',
  6: 'smpte170m',
  7: 'smpte240m',
  8: 'linear',
  13: 'srgb',
  14: 'bt2020-10',
  15: 'bt2020-12',
  16: 'smpte2084',
  17: 'smpte428',
  18: 'arib-std-b67',
};
const MATRIX: Record<number, string> = {
  0: 'identity',
  1: 'bt709',
  4: 'fcc',
  5: 'bt470bg',
  6: 'smpte170m',
  7: 'smpte240m',
  9: 'bt2020nc',
  10: 'bt2020c',
};
const RANGE: Record<number, string> = {
  0: 'unspecified',
  1: 'limited',
  2: 'full',
};

function name(table: Record<number, string>, code: number): string {
  return table[code] ?? `code${code}`;
}

/** `bt709/bt709/bt709/limited` (primaries/transfer/matrix/range). */
export function colourTagsName(c: ExportVideoReport['colour']): string {
  return [
    name(PRIMARIES, c.primaries),
    name(TRANSFER, c.transfer),
    name(MATRIX, c.matrix),
    name(RANGE, c.range),
  ].join('/');
}

export type OutputSize = { width: number; height: number };

/**
 * Expected output size: upright size, longest side scaled to `maxSide` by
 * truncation (never enlarged), each side at least 2 and even.
 */
export function expectedOutputSize(
  upright: OutputSize,
  maxSide: number | undefined
): OutputSize {
  let { width, height } = upright;
  const longest = Math.max(width, height);
  if (maxSide && maxSide > 0 && longest > maxSide) {
    const scale = maxSide / longest;
    width = Math.trunc(width * scale);
    height = Math.trunc(height * scale);
  }
  const even = (v: number) => Math.max(2, v - (v % 2));
  return { width: even(width), height: even(height) };
}

function imageSize(uri: string): Promise<OutputSize> {
  return new Promise((resolve, reject) => {
    Image.getSize(
      uri,
      (width, height) => resolve({ width, height }),
      (err) => reject(err instanceof Error ? err : new Error(String(err)))
    );
  });
}

/** The clip's upright size, from an unscaled still of its first frame. */
export async function probeUprightSize(
  video: OfflineVideoBufferIdSource,
  ptsUs: number
): Promise<OutputSize> {
  const rel = `SherpaOnnxFileIO/upright-${Date.now()}.png`;
  const still = await exportVideoFrame(
    video,
    ptsUs,
    { kind: 'app', base: 'cache', path: rel },
    { format: 'png' }
  );
  if (still.kind !== 'fs') {
    throw new Error('Expected a filesystem still');
  }
  try {
    return await imageSize(
      still.path.startsWith('file://') ? still.path : `file://${still.path}`
    );
  } finally {
    await unlink(still.path).catch(() => {});
  }
}

export function countPhases(phases: string[]): {
  paused: number;
  resumed: number;
} {
  return {
    paused: phases.filter((p) => p === 'paused').length,
    resumed: phases.filter((p) => p === 'resumed').length,
  };
}

/** Plain-text readout lines for an export report. */
export function describeExportReport(
  report: ExportVideoReport | undefined,
  expected: OutputSize | null,
  phases: string[]
): string[] {
  if (!report) {
    return ['report: none'];
  }
  const fps = report.videoMs > 0 ? (report.frames * 1000) / report.videoMs : 0;
  const counts = countPhases(phases);
  const sizeOk =
    expected !== null &&
    expected.width === report.width &&
    expected.height === report.height;
  return [
    `renderer: ${report.renderer}`,
    `decode path: ${report.decodePath}`,
    `encoder input: ${report.encoderInput} (${report.encoderInputReason})`,
    `colour plan: ${report.colourPlan}`,
    `colour tags: ${colourTagsName(report.colour)}`,
    // E25: what the file is (older reports have none of these fields).
    `dynamic range: ${report.dynamicRange ?? 'sdr'}, ${
      report.bitDepth ?? 8
    }-bit, Dolby Vision ${report.dolbyVision ?? 'none'}${
      report.masteringDisplay
        ? `, mastering display ${report.masteringDisplay.maxLuminance} cd/m2`
        : ''
    }${report.contentLight ? `, MaxCLL ${report.contentLight.maxCll}` : ''}`,
    expected
      ? `size: expected ${expected.width}×${expected.height} vs file ${
          report.width
        }×${report.height} (report) ${sizeOk ? 'OK' : 'MISMATCH'}`
      : `size: file ${report.width}×${report.height} (report)`,
    `duration: ${(report.durationUs / 1000).toFixed(1)} ms, ${
      report.frames
    } frames`,
    `video: ${report.videoMs} ms, ${fps.toFixed(1)} fps`,
    `decoded frames: ${report.decodedFrames}, seeks: ${report.decoderSeeks}`,
    `decoders at once: ${report.decoders ?? 1}`,
    `config: after ${report.configAfterFrames} frames${
      report.configByFlush ? ' (by flush)' : ''
    }`,
    `pauses: ${report.pauses} (phases paused ${counts.paused}, resumed ${counts.resumed})`,
    `phases: ${phases.join(' → ') || 'none'}`,
  ];
}
