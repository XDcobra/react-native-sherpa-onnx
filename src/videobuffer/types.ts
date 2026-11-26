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
  /**
   * Where the latest video frame ends: its PTS plus one frame interval of the
   * latest frames (a picture gap or B-frame order is not its duration). After
   * finalize it is the buffer's one end (`seekableEndUs`, the preview's
   * duration, an export's end).
   */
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

/**
 * Where a live video buffer keeps what left the RAM ring.
 * - 'session' (default): a spool for the whole recording, deleted on release.
 * - 'none': ring only.
 * - { mode: 'maxSeconds', seconds }: a spool that keeps the newest `seconds`
 *   (> 0) and deletes older data while recording (event `spoolOverflow`).
 * - { mode: 'path', directory }: a spool in `directory`, kept after release.
 */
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
  /**
   * `asFast` (default): as fast as the file reads. `realtime`: each packet is
   * due when the newest frame so far is due, on the wall clock from the first
   * (the ingest takes the clip's duration, also with B-frames).
   */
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
  | 'finished'
  | 'audioTapGap';

/**
 * One live video buffer event. Fields per `type`:
 * - `packetsAppended`: a frame entered the buffer; `liveEdgeUs`, `frameCount`, `totalFramesWritten`.
 * - `gopCommitted`: a GOP is complete (the next keyframe arrived, or the buffer was
 *   finalized); `liveEdgeUs`, `frameCount`.
 * - `spoolOverflow` / `spoolError`: `totalFramesWritten`.
 * - `finished`: `frameCount`.
 * - `audioTapGap`: the audio tap of {@link createLiveAudioBufferFromLiveVideo} skipped
 *   audio the buffer had dropped; `sampleIndex`, `mediaTimeMs`, `skippedMs`.
 *
 * `frameCount` is the frames the buffer holds in its timeline (as `getVideoBufferInfo`).
 */
export interface LiveVideoBufferEvent {
  type: LiveVideoBufferEventType;
  liveBufferId: string;
  frameCount?: number;
  totalFramesWritten?: number;
  liveEdgeUs?: number;
  /** `audioTapGap`: the tap's PCM sample at which the media time jumps. */
  sampleIndex?: number;
  /** `audioTapGap`: media time of PCM sample `sampleIndex`, in ms. */
  mediaTimeMs?: number;
  /** `audioTapGap`: how much audio is missing before `sampleIndex`, in ms. */
  skippedMs?: number;
}

/** Options of {@link createLiveAudioBufferFromLiveVideo}. */
export interface CreateLiveAudioFromLiveVideoOptions {
  /** PCM rate of the tap. Omitted: 16000. `0`: the clip's audio rate. */
  targetSampleRateHz?: number;
  /**
   * In-memory ring of the tap's live AudioBuffer, in seconds (its `ringSeconds`).
   * Omitted: the live AudioBuffer default (60).
   */
  windowSeconds?: number;
}

export interface ExportVideoFrameOptions {
  format?: 'jpeg' | 'png' | 'webp' | 'heic';
  maxSide?: number;
  quality?: number;
  encodePolicy?: import('../codec/types').CodecPolicy;
}

export type VideoExportContainer = 'mp4' | 'mov' | 'mkv' | 'webm';
export type VideoExportCodec = 'h264' | 'hevc' | 'vp9';

export interface ExportVideoOptions {
  codec?: VideoExportCodec;
  bitrate?: number;
  /** Half-open range `[fromUs, toUs)`; a frame is kept when its midpoint is in it. */
  fromUs?: number;
  toUs?: number;
  maxSide?: number;
  decodePolicy?: import('../codec/types').CodecPolicy;
  encodePolicy?: import('../codec/types').CodecPolicy;
  /** Default true. False writes a video-only file. */
  includeAudio?: boolean;
  onProgress?: (e: { percent: number; encodedUs: number }) => void;
  signal?: AbortSignal;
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
