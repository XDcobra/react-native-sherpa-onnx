import type { FileSource } from '../fileio/types';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import type { OfflineVideoBufferIdSource } from '../videobuffer/types';

/**
 * Where the audio comes from.
 * - `file`: an audio (or video) file any format the SDK's FFmpeg decodes, read
 *   at its own sample rate and streamed: no PCM is kept while the peaks are computed.
 * - `buffer`: an offline AudioBuffer, read in place.
 * - `video`: the audio track of an offline VideoBuffer (`track` 0, the only one), streamed.
 */
export type AudioPeaksSource =
  | { file: FileSource }
  | { buffer: OfflineAudioBufferIdSource }
  | { video: OfflineVideoBufferIdSource; track?: 0 };

/**
 * The peaks of one source: for every bucket the lowest and the highest sample,
 * per output channel. Give exactly one of `bucketUs` and `buckets`.
 *
 * Bucket `i` holds the frames
 * `[floor(i·bucketUs·rate/1e6), floor((i+1)·bucketUs·rate/1e6))` counted from
 * the first frame of the range; the last bucket may be shorter.
 */
export interface ComputeAudioPeaksOptions {
  /** Length of one bucket (µs). At least one frame (`bucketUs · rate ≥ 1e6`). */
  bucketUs?: number;
  /**
   * At most this many buckets over the range: the length is chosen from the
   * source's duration, and doubled while the audio runs longer than that (a
   * file whose length is only an estimate), so the memory stays bounded. The
   * result may have fewer buckets; read `bucketUs` for the length it used.
   */
  buckets?: number;
  /**
   * 1 (default): the channels averaged. 2: left and right (a mono source gives
   * the same values twice).
   */
  channels?: 1 | 2;
  /** Start of the range on the source timeline (µs, default 0). */
  fromUs?: number;
  /** End of the range (µs, default: the end). */
  toUs?: number;
  /**
   * Largest result in buckets with `bucketUs` (default 4 194 304, 32 MiB for
   * one channel); more fails with `AUDIO_PEAKS_TOO_LARGE`.
   */
  maxBuckets?: number;
  /** Aborts the computation (`AUDIO_PEAKS_CANCELLED`). */
  signal?: AbortSignal;
}

export interface CopyAudioPeaksOptions {
  /** First bucket to copy (default 0). */
  fromBucket?: number;
  /** Buckets to copy (default: all that fit the destination). */
  bucketCount?: number;
  /**
   * Merge this many neighbouring buckets into one (min of mins, max of maxes):
   * a coarser zoom level without computing again. Default 1.
   */
  mergeBuckets?: number;
}

export interface RenderAudioPeaksImageOptions {
  /** First bucket of the first image (default 0). */
  fromBucket?: number;
  /** Buckets one image covers: image `i` starts at `fromBucket + i · bucketsPerImage`. */
  bucketsPerImage: number;
  /** Images to draw (default 1). */
  images?: number;
  /** Pixels per image. With two channels, left is drawn above right. */
  width: number;
  height: number;
  /** Scales the amplitude (default 1: a full-scale sample reaches the lane's edge). */
  gain?: number;
  /** `#rgb` or `#rrggbb` (default `#2563eb`; the image has no alpha). */
  waveColor?: string;
  /** `#rgb` or `#rrggbb` (default `#111827`). */
  backgroundColor?: string;
}

export interface AudioPeaksImages {
  /** One offline image buffer: frame `i` is image `i` (RGB). Show it with `OfflineImageBufferFrameView`; release it when done. */
  image: import('../imagebuffer/types').OfflineImageBufferRef;
  width: number;
  height: number;
  images: number;
}

export interface AudioPeaks {
  /** The native handle (`pk_…`). */
  readonly peaksId: string;
  readonly bucketCount: number;
  /** The bucket length the peaks have (µs). */
  readonly bucketUs: number;
  /** 1 or 2. */
  readonly channels: 1 | 2;
  readonly sampleRate: number;
  /** Floats per bucket: `channels · 2`, laid out `[min, max]` per channel. */
  readonly floatsPerBucket: number;
  /** Length of the audio the peaks cover (µs). */
  readonly durationUs: number;
  /** Source time of bucket 0 (µs). */
  readonly startUs: number;
  /** Size of the result in native memory (`bucketCount · floatsPerBucket · 4`). */
  readonly byteLength: number;
  /** Time the computation took (ms). */
  readonly computeMs: number;
  /** The most native memory the computation itself held (the result it grew). */
  readonly workingBytes: number;
  /** Frames that went into the peaks. */
  readonly decodedFrames: number;
  /**
   * Copies buckets into `dest` (a `Float32Array`, reusable: nothing is
   * allocated). Returns the buckets written: as many as asked, the peaks have
   * and `dest` holds.
   */
  copyInto(dest: Float32Array, options?: CopyAudioPeaksOptions): number;
  /** `copyInto` into a new array (for small slices; large ones should reuse one). */
  read(options?: CopyAudioPeaksOptions): Float32Array;
  /**
   * Draws the peaks natively into an image buffer (one frame per tile): a
   * timeline then shows a waveform with one `ImageView` per tile and no
   * per-frame work in JavaScript.
   */
  renderImage(options: RenderAudioPeaksImageOptions): Promise<AudioPeaksImages>;
  /** Frees the native result. Idempotent. */
  destroy(): Promise<void>;
}

/** Native memory the computed peaks hold in total. */
export interface AudioPeaksStats {
  count: number;
  bytes: number;
}

/** Error codes of the audio peaks API. */
export const AudioPeaksErrorCode = {
  CANCELLED: 'AUDIO_PEAKS_CANCELLED',
  INVALID_ARGUMENT: 'AUDIO_PEAKS_INVALID_ARGUMENT',
  NOT_FOUND: 'AUDIO_PEAKS_NOT_FOUND',
  SOURCE_FAILED: 'AUDIO_PEAKS_SOURCE_FAILED',
  TOO_LARGE: 'AUDIO_PEAKS_TOO_LARGE',
} as const;

export type AudioPeaksErrorCode =
  (typeof AudioPeaksErrorCode)[keyof typeof AudioPeaksErrorCode];
