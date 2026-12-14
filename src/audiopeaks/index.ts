/**
 * Audio peaks — public API for react-native-sherpa-onnx/audiopeaks.
 *
 * `computeAudioPeaks` streams the decode and keeps only the min / max per
 * bucket, natively; JavaScript gets a small description and copies slices into
 * its own `Float32Array` when it draws (`copyInto`, a JSI copy: no large array
 * crosses the bridge).
 */
import { TurboModuleRegistry } from 'react-native';
import type { Spec } from '../NativeSherpaOnnx';
import { requireJsi } from '../audiobuffer/jsi';
import { resolvePipelineAudioBufferId } from '../audiobuffer';
import { resolveOfflineVideoBufferId } from '../videobuffer/ids';
import type {
  AudioPeaks,
  AudioPeaksSource,
  AudioPeaksStats,
  ComputeAudioPeaksOptions,
  CopyAudioPeaksOptions,
  AudioPeaksImages,
} from './types';
import { getOfflineImageBufferInfo } from '../imagebuffer';
import { createEngineLifecycle } from '../engine/engineLifecycle';
import { sdkError } from '../sdkError';

export type {
  AudioPeaks,
  AudioPeaksSource,
  AudioPeaksStats,
  ComputeAudioPeaksOptions,
  CopyAudioPeaksOptions,
  AudioPeaksImages,
  RenderAudioPeaksImageOptions,
} from './types';

const getNative = (): Spec =>
  TurboModuleRegistry.getEnforcing<Spec>('SherpaOnnx');

let operationCounter = 0;

function invalid(message: string): Error {
  return sdkError('AUDIO_PEAKS_INVALID_ARGUMENT', message);
}

function wholeUs(v: unknown, what: string, min: number): number {
  if (typeof v !== 'number' || !Number.isFinite(v) || v < min) {
    throw invalid(`${what} must be a finite number >= ${min}`);
  }
  const n = Math.round(v);
  if (!Number.isSafeInteger(n)) {
    throw invalid(`${what} must be a safe integer`);
  }
  return n;
}

function encodeSource(source: AudioPeaksSource): {
  kind: number;
  ref?: string;
  file?: unknown;
} {
  const s = source as Record<string, unknown> | undefined;
  if (!s || typeof s !== 'object') throw invalid('source is missing');
  if ('file' in s) {
    if (!s.file || typeof s.file !== 'object') {
      throw invalid('source.file must be a FileSource');
    }
    return { kind: 1, file: s.file };
  }
  if ('buffer' in s) {
    const id = resolvePipelineAudioBufferId(s.buffer as never);
    if (!id.startsWith('off_')) {
      throw invalid('source.buffer must be an offline AudioBuffer');
    }
    return { kind: 0, ref: id };
  }
  if ('video' in s) {
    if ((s.track ?? 0) !== 0) throw invalid('source.track must be 0');
    return { kind: 2, ref: resolveOfflineVideoBufferId(s.video as never) };
  }
  throw invalid('source needs file, buffer or video');
}

/** A color option as the caller wrote it (parsed natively), or the default. */
function colorOption(value: string | undefined, fallback: string): string {
  if (value === undefined) return fallback;
  return typeof value === 'string' ? value : String(value);
}

function copyChecked(
  peaksId: string,
  bucketCount: number,
  floatsPerBucket: number,
  dest: Float32Array,
  options?: CopyAudioPeaksOptions
): number {
  if (!(dest instanceof Float32Array)) {
    throw invalid('copyInto needs a Float32Array destination');
  }
  const from = options?.fromBucket ?? 0;
  const merge = options?.mergeBuckets ?? 1;
  if (!Number.isInteger(from) || from < 0) {
    throw invalid('fromBucket must be an integer >= 0');
  }
  if (!Number.isInteger(merge) || merge < 1) {
    throw invalid('mergeBuckets must be an integer >= 1');
  }
  const fit = Math.floor(dest.length / floatsPerBucket);
  const asked = options?.bucketCount ?? fit;
  if (!Number.isInteger(asked) || asked < 0) {
    throw invalid('bucketCount must be an integer >= 0');
  }
  const groups = Math.max(0, Math.ceil((bucketCount - from) / merge));
  const n = Math.min(asked, fit, groups);
  if (n === 0) return 0;
  const jsi = requireJsi();
  if (typeof jsi.copyAudioPeaksInto !== 'function') {
    throw sdkError(
      'AUDIO_JSI_NOT_INSTALLED',
      'copyAudioPeaksInto is not available in SherpaOnnx JSI'
    );
  }
  return jsi.copyAudioPeaksInto(
    peaksId,
    from,
    dest.buffer as ArrayBuffer,
    dest.byteOffset,
    n,
    merge
  );
}

/**
 * Computes the peaks of `source`: the lowest and highest sample per bucket,
 * streamed (the decoded audio is never kept, so memory is the size of the
 * result whatever the file's length).
 * @throws {Error} `AUDIO_PEAKS_INVALID_ARGUMENT` — neither or both of `bucketUs` / `buckets`, a bucket shorter than a frame, a bad range or channel count, or above Number.MAX_SAFE_INTEGER.
 * @throws {Error} `AUDIO_PEAKS_SOURCE_FAILED` — the source cannot be read or decoded (missing file, video without audio, empty range).
 * @throws {Error} `AUDIO_PEAKS_TOO_LARGE` — more than `maxBuckets` buckets with `bucketUs`.
 * @throws {Error} `AUDIO_PEAKS_CANCELLED` — `signal` aborted.
 */
export async function computeAudioPeaks(
  source: AudioPeaksSource,
  options: ComputeAudioPeaksOptions
): Promise<AudioPeaks> {
  const o = options ?? {};
  const hasLen = o.bucketUs !== undefined;
  const hasCount = o.buckets !== undefined;
  if (hasLen === hasCount) {
    throw invalid('give exactly one of bucketUs and buckets');
  }
  const channels = o.channels ?? 1;
  if (channels !== 1 && channels !== 2)
    throw invalid('channels must be 1 or 2');
  const numbers = [
    channels,
    hasLen ? wholeUs(o.bucketUs, 'bucketUs', 1) : 0,
    hasCount ? wholeUs(o.buckets, 'buckets', 1) : 0,
    o.fromUs === undefined ? 0 : wholeUs(o.fromUs, 'fromUs', 0),
    o.toUs === undefined ? -1 : wholeUs(o.toUs, 'toUs', 1),
    o.maxBuckets === undefined ? 0 : wholeUs(o.maxBuckets, 'maxBuckets', 1),
  ];
  const encoded = encodeSource(source);
  const signal = o.signal;
  if (signal?.aborted) {
    throw sdkError('AUDIO_PEAKS_CANCELLED', 'aborted');
  }
  const operationId = `peaks_${Date.now().toString(36)}_${++operationCounter}`;
  const native = getNative();
  const onAbort = () => {
    native.cancelAudioPeaks(operationId).catch(() => {});
  };
  signal?.addEventListener('abort', onAbort);
  let raw: Record<string, unknown>;
  try {
    raw = (await native.computeAudioPeaks({
      ...encoded,
      numbers,
      operationId,
    } as unknown as Object)) as Record<string, unknown>;
  } finally {
    signal?.removeEventListener('abort', onAbort);
  }
  if (signal?.aborted) {
    // The abort came while the call finished: its result is nobody's.
    if (raw.peaksId != null) {
      try {
        await native.destroyAudioPeaks(String(raw.peaksId));
      } catch {
        // already gone
      }
    }
    throw sdkError('AUDIO_PEAKS_CANCELLED', 'aborted');
  }
  const peaksId = String(raw.peaksId ?? '');
  const bucketCount = Number(raw.bucketCount ?? 0);
  const ch: 1 | 2 = Number(raw.channels ?? 1) === 2 ? 2 : 1;
  const floatsPerBucket = ch * 2;
  const lifecycle = createEngineLifecycle({
    // The catalog has no destroyed code of its own: a call after destroy is the not-found code.
    destroyedCode: 'AUDIO_PEAKS_NOT_FOUND',
    instanceId: peaksId,
    label: 'Audio peaks',
  });
  const live = lifecycle.guard;
  const peaks: AudioPeaks = {
    peaksId,
    bucketCount,
    bucketUs: Number(raw.bucketUs ?? 0),
    channels: ch,
    sampleRate: Number(raw.sampleRate ?? 0),
    floatsPerBucket,
    durationUs: Number(raw.durationUs ?? 0),
    startUs: Number(raw.startUs ?? 0),
    byteLength: Number(raw.byteLength ?? 0),
    computeMs: Number(raw.computeMs ?? 0),
    workingBytes: Number(raw.workingBytes ?? 0),
    decodedFrames: Number(raw.decodedFrames ?? 0),
    copyInto(dest, copyOptions) {
      live();
      return copyChecked(
        peaksId,
        bucketCount,
        floatsPerBucket,
        dest,
        copyOptions
      );
    },
    read(copyOptions) {
      live();
      const from = copyOptions?.fromBucket ?? 0;
      const merge = copyOptions?.mergeBuckets ?? 1;
      const groups = Math.max(0, Math.ceil((bucketCount - from) / merge));
      const n = Math.min(copyOptions?.bucketCount ?? groups, groups);
      const dest = new Float32Array(n * floatsPerBucket);
      const written = copyChecked(peaksId, bucketCount, floatsPerBucket, dest, {
        ...copyOptions,
        bucketCount: n,
      });
      return written === n ? dest : dest.slice(0, written * floatsPerBucket);
    },
    async renderImage(opts) {
      live();
      if (!opts || typeof opts !== 'object')
        throw invalid('renderImage needs options');
      const images = opts.images ?? 1;
      const gain = opts.gain ?? 1;
      const from = opts.fromBucket ?? 0;
      for (const [v, what, min] of [
        [opts.bucketsPerImage, 'bucketsPerImage', 1],
        [opts.width, 'width', 1],
        [opts.height, 'height', 1],
        [images, 'images', 1],
        [from, 'fromBucket', 0],
      ] as Array<[number, string, number]>) {
        if (!Number.isInteger(v) || v < min) {
          throw invalid(`${what} must be an integer >= ${min}`);
        }
      }
      if (!(gain > 0) || !Number.isFinite(gain))
        throw invalid('gain must be > 0');
      const res = (await native.renderAudioPeaksImage(
        peaksId,
        [from, opts.bucketsPerImage, images, opts.width, opts.height, gain],
        colorOption(opts.waveColor, '#2563eb'),
        colorOption(opts.backgroundColor, '#111827')
      )) as Record<string, unknown>;
      const info = await getOfflineImageBufferInfo(
        String(res.imageBufferId) as never
      );
      return {
        image: {
          info,
          bufferId: info.bufferId as AudioPeaksImages['image']['bufferId'],
        },
        width: Number(res.width),
        height: Number(res.height),
        images: Number(res.images),
      };
    },
    destroy() {
      return lifecycle.destroyOnce(() => native.destroyAudioPeaks(peaksId));
    },
  };
  return peaks;
}

/** Native memory held by computed peaks that are not yet destroyed. */
export async function getAudioPeaksStats(): Promise<AudioPeaksStats> {
  const raw = (await getNative().getAudioPeaksStats()) as Record<
    string,
    unknown
  >;
  return { count: Number(raw.count ?? 0), bytes: Number(raw.bytes ?? 0) };
}
export { AudioPeaksErrorCode } from './types';
