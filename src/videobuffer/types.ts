/**
 * Pipeline video buffer types for react-native-sherpa-onnx/videobuffer.
 *
 * OfflineVideoBuffer: immutable container + index.
 * LiveVideoBuffer: recording → finished (CAS, never back).
 */

export type PipelineVideoBufferKind = 'offlineVideoBuffer' | 'liveVideoBuffer';

export type OfflineVideoBufferState = 'immutable';
export type LiveVideoBufferState = 'recording' | 'finished';

export interface VideoAudioTrackInfo {
  codec: string;
  decodable: boolean;
  sampleRate: number;
  channels: number;
  startMs: number;
  durationMs: number;
}

export interface OfflineVideoBufferInfo {
  bufferId: string;
  kind: 'offlineVideoBuffer';
  state: 'immutable';
  frameCount: number;
  seekableStartUs?: number;
  seekableEndUs?: number;
  audio: VideoAudioTrackInfo | null;
  decoder?: import('../codec/types').CodecDecision;
}

export interface LiveVideoBufferInfo {
  bufferId: string;
  kind: 'liveVideoBuffer';
  state: LiveVideoBufferState;
  frameCount: number;
  totalFramesWritten: number;
  ringEvictedFrames: number;
  hasActiveSpool: boolean;
  liveEdgeUs?: number;
  seekableStartUs?: number;
  seekableEndUs?: number;
  audio: VideoAudioTrackInfo | null;
  decoder?: import('../codec/types').CodecDecision;
}

export type PipelineVideoBufferInfo =
  | OfflineVideoBufferInfo
  | LiveVideoBufferInfo;

export type OfflineVideoBufferHandle = string & {
  readonly __brand: 'OfflineVideoBufferHandle';
};

export type LiveVideoBufferHandleRecording = string & {
  readonly __brand: 'LiveVideoBufferHandleRecording';
};

export type LiveVideoBufferHandleFinished = string & {
  readonly __brand: 'LiveVideoBufferHandleFinished';
};

export type LiveVideoBufferHandle =
  | LiveVideoBufferHandleRecording
  | LiveVideoBufferHandleFinished;

export interface OfflineVideoBufferRef {
  info: OfflineVideoBufferInfo;
  bufferId: OfflineVideoBufferHandle;
}

export interface LiveVideoBufferRef {
  info: LiveVideoBufferInfo;
  bufferId: LiveVideoBufferHandleRecording;
  unsubscribeEvents: () => void;
}

export type LiveVideoBufferFinishedRef = {
  bufferId: LiveVideoBufferHandleFinished;
  info: LiveVideoBufferInfo;
};

export type OfflineVideoBufferIdSource =
  | OfflineVideoBufferRef
  | OfflineVideoBufferHandle
  | LiveVideoBufferFinishedRef
  | LiveVideoBufferHandleFinished
  | string;

export type LiveVideoBufferIdSource =
  | LiveVideoBufferRef
  | LiveVideoBufferHandleRecording
  | LiveVideoBufferHandleFinished
  | string;

export type PipelineVideoBufferIdSource =
  | OfflineVideoBufferRef
  | LiveVideoBufferRef
  | PipelineVideoBufferInfo
  | OfflineVideoBufferHandle
  | LiveVideoBufferHandle
  | string;

export type VideoRetention =
  | 'session'
  | 'none'
  | { mode: 'maxSeconds'; seconds: number }
  | { mode: 'path'; directory: string };

export interface CreateEmptyLiveVideoBufferOptions {
  ringSeconds?: number;
  retention?: VideoRetention;
  decodePolicy?: import('../codec/types').CodecPolicy;
}

export interface IngestFileToLiveOptions {
  pacing?: 'realtime' | 'asFast';
  includeAudio?: boolean;
}

export interface CreateOfflineVideoBufferFromFileOptions {
  decodePolicy?: import('../codec/types').CodecPolicy;
}

export interface CreateOfflineImageFromVideoOptions {
  sampling?: 'all' | 'keyframes' | 'fps' | 'uniform' | 'times';
  fps?: number;
  uniformCount?: number;
  timesUs?: number[];
  maxSide?: number;
  decodePolicy?: import('../codec/types').CodecPolicy;
  onProgress?: (e: {
    percent: number;
    completed: number;
    total: number;
    ptsUs: number;
  }) => void;
  signal?: AbortSignal;
}

export type LiveVideoBufferEventType =
  | 'packetsAppended'
  | 'gopCommitted'
  | 'spoolOverflow'
  | 'spoolError'
  | 'finished';

export interface LiveVideoBufferEvent {
  type: LiveVideoBufferEventType;
  liveBufferId: string;
  frameCount?: number;
  totalFramesWritten?: number;
  liveEdgeUs?: number;
}

export interface ExportVideoFrameOptions {
  format?: 'jpeg' | 'png' | 'webp' | 'heic';
  maxSide?: number;
  quality?: number;
  encodePolicy?: import('../codec/types').CodecPolicy;
}

export type VideoExportContainer = 'mp4' | 'mov' | 'mkv' | 'webm';
export type VideoExportCodec = 'h264' | 'hevc' | 'vp9';

/**
 * A range of the clip, half-open `[fromUs, toUs)` on the clip timeline (µs).
 * It keeps the frames whose midpoint (`ptsUs` + half a frame) lies in it, so
 * ranges that share a boundary hold every frame exactly once, also when the
 * boundary falls inside a frame. A range shorter than one frame keeps the
 * frame covering `fromUs`. Its sound is cut at the edges of the kept frames.
 */
export interface ExportVideoClipSegment {
  fromUs: number;
  toUs: number;
  blankUs?: never;
}

/**
 * A gap of `blankUs` (µs, > 0) in the output: black picture at the output
 * size and frame rate, rounded to whole frames like a clip range (frame k is
 * in the blank when its midpoint is before `blankUs`; at least one). With
 * `audio: { source: 'track' }` the sound is silence there; a `buffer` sound
 * already covers the whole output timeline and plays on. Overlays and other
 * output-timed items show on the black.
 */
export interface ExportVideoBlankSegment {
  blankUs: number;
  fromUs?: never;
  toUs?: never;
}

/** One entry of the output timeline: a clip range or a blank. */
export type ExportVideoSegment =
  | ExportVideoClipSegment
  | ExportVideoBlankSegment;

/**
 * Sound of the exported file.
 * - `track`: the clip's own audio, cut like the picture (default).
 * - `none`: no audio stream.
 *   Mono or stereo like the clip's track.
 * - `buffer`: a mono or stereo offline AudioBuffer; its first sample is at
 *   output time 0. It is cut or padded with silence to the length of the export.
 * - `mix`: a mix plan (or a mixer made with `createAudioMixer`), mixed natively;
 *   its time 0 is output time 0, cut or padded like a buffer. Mono or stereo
 *   like the plan's `channels`.
 */
export type ExportVideoAudio =
  | { source: 'track' }
  | { source: 'none' }
  | {
      source: 'buffer';
      buffer: import('../audiobuffer/types').OfflineAudioBufferIdSource;
    }
  | {
      source?: 'mix';
      mix:
        | import('../audiomix/types').MixPlan
        | import('../audiomix/types').AudioMixer;
    };

/**
 * An image drawn over the picture for `[fromUs, toUs)` of the **output**
 * timeline. `x`, `y`, `w`, `h` are fractions (`0..1`) of the output frame; the
 * image is scaled into that rectangle. PNG keeps its alpha channel.
 */
export interface ExportVideoOverlay {
  /** PNG (alpha), JPEG, BMP or TGA file. */
  image: import('../fileio/types').FileSource;
  fromUs: number;
  toUs: number;
  x: number;
  y: number;
  w: number;
  h: number;
  /** Multiplies the image alpha. Default 1. */
  opacity?: number;
}

/** One subtitle line, `[fromUs, toUs)` on the **output** timeline. */
export interface ExportVideoTextCue {
  fromUs: number;
  toUs: number;
  /** Plain text; `\n` is a line break. */
  text: string;
}

/** Subtitle codec of a text track. */
export type ExportVideoTextCodec = 'mov_text' | 'subrip' | 'ass' | 'webvtt';

/**
 * A switchable subtitle stream (one per language). Codec by container:
 * mp4 / mov → `mov_text`, mkv → `subrip` (or `ass` / `webvtt`), webm → `webvtt`.
 */
export interface ExportVideoTextTrack {
  cues: ExportVideoTextCue[];
  /** ISO 639-2 code, three lower-case letters (`deu`, `eng`). */
  language?: string;
  /** Track name shown by players that support it (mkv / webm). */
  title?: string;
  /** Mark as the default track (at most one). */
  default?: boolean;
  /** Override the container's default codec (mkv only has a choice). */
  codec?: ExportVideoTextCodec;
}

/** What `exportVideo` is doing when it reports progress. */
export type ExportVideoPhase = 'audio' | 'video' | 'finishing';

export interface ExportVideoProgress {
  /** 0..100 over the whole export, never goes back; 100 once at the end. */
  percent: number;
  /** Output time written so far (µs). */
  encodedUs: number;
  phase: ExportVideoPhase;
}

export interface ExportVideoOptions {
  codec?: VideoExportCodec;
  bitrate?: number;
  /**
   * Single range of the clip, half-open `[fromUs, toUs)`; a frame is kept when
   * its midpoint is in it. Not allowed together with `segments`.
   */
  fromUs?: number;
  toUs?: number;
  /**
   * Ranges of the clip and blanks, played back to back in this order (any
   * order, repeats allowed; blanks anywhere, also alone for a black picture).
   * The output timeline starts at 0. Every entry lasts whole frames: a range
   * keeps the frames whose midpoint is in it, a blank is rounded to whole
   * frames the same way, and the next entry starts where those frames end.
   * Not allowed together with `fromUs` / `toUs`.
   */
  segments?: ExportVideoSegment[];
  maxSide?: number;
  decodePolicy?: import('../codec/types').CodecPolicy;
  encodePolicy?: import('../codec/types').CodecPolicy;
  /** Sound of the file. Default `{ source: 'track' }`. */
  audio?: ExportVideoAudio;
  /**
   * @deprecated Use `audio: { source: 'none' }`. `false` writes a video-only file.
   */
  includeAudio?: boolean;
  /** Images blended over the picture before encoding (e.g. burned-in captions). */
  overlays?: ExportVideoOverlay[];
  /** Switchable subtitle tracks written into the file. */
  textTracks?: ExportVideoTextTrack[];
  onProgress?: (e: ExportVideoProgress) => void;
  signal?: AbortSignal;
}

export interface ConfigureVideoBufferOptions {
  /** @deprecated Use configureCodecs({ budgets }) from react-native-sherpa-onnx/codec. */
}

export type VideoFileDurationProbe = {
  durationUs: number;
  isExact: boolean;
};

export type VideoFileContainerProbe = {
  inputFormatName: string;
  codecName: string;
  codedWidth: number;
  codedHeight: number;
  audioCodecName?: string;
};

export interface CreateOfflineAudioFromVideoOptions {
  targetSampleRateHz?: number;
  rangeMs?: { startMs: number; endMs: number };
  onProgress?: (e: { percent: number; decodedMs: number }) => void;
  signal?: AbortSignal;
}

export interface VideoAudioExtractResult {
  audio: import('../audiobuffer/types').OfflineAudioBufferRef;
  mediaStartMs: number;
  sourceCodec: string;
  sourceSampleRate: number;
  sourceChannels: number;
}
