/**
 * Pipeline video buffer types for react-native-sherpa-onnx/videobuffer.
 *
 * OfflineVideoBuffer: immutable container + index.
 * LiveVideoBuffer: recording → finished (CAS, never back).
 */

/**
 * Error codes of the video buffer calls (`VIDEO_...`), as the `code` of a
 * rejection. Preview codes (`VIDEO_PREVIEW_...`) are `VideoPreviewErrorCode`.
 */
export const VideoBufferErrorCode = {
  INVALID_ARGUMENT: 'VIDEO_INVALID_ARGUMENT',
  BUFFER_NOT_FOUND: 'VIDEO_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'VIDEO_BUFFER_KIND_MISMATCH',
  BUFFER_INVALID_STATE: 'VIDEO_BUFFER_INVALID_STATE',
  FFMPEG_DISABLED: 'VIDEO_FFMPEG_DISABLED',
  CONTAINER_UNSUPPORTED: 'VIDEO_CONTAINER_UNSUPPORTED',
  NO_VIDEO_TRACK: 'VIDEO_NO_VIDEO_TRACK',
  NO_AUDIO_TRACK: 'VIDEO_NO_AUDIO_TRACK',
  CODEC_UNSUPPORTED: 'VIDEO_CODEC_UNSUPPORTED',
  AUDIO_CODEC_UNSUPPORTED: 'VIDEO_AUDIO_CODEC_UNSUPPORTED',
  AUDIO_DECODE_FAILED: 'VIDEO_AUDIO_DECODE_FAILED',
  DURATION_UNKNOWN: 'VIDEO_DURATION_UNKNOWN',
  FILE_CORRUPT: 'VIDEO_FILE_CORRUPT',
  DECODE_FAILED: 'VIDEO_DECODE_FAILED',
  FRAME_OUT_OF_RANGE: 'VIDEO_FRAME_OUT_OF_RANGE',
  FRAME_EVICTED: 'VIDEO_FRAME_EVICTED',
  SPOOL_IO: 'VIDEO_SPOOL_IO',
  DECODER_BUSY: 'VIDEO_DECODER_BUSY',
  DECODER_UNAVAILABLE: 'VIDEO_DECODER_UNAVAILABLE',
  DECODER_BUDGET_EXCEEDED: 'VIDEO_DECODER_BUDGET_EXCEEDED',
  SW_DECODER_DISABLED: 'VIDEO_SW_DECODER_DISABLED',
  SW_ENCODER_DISABLED: 'VIDEO_SW_ENCODER_DISABLED',
  ENCODER_BUSY: 'VIDEO_ENCODER_BUSY',
  ENCODER_UNAVAILABLE: 'VIDEO_ENCODER_UNAVAILABLE',
  ENCODE_FAILED: 'VIDEO_ENCODE_FAILED',
  HDR_EXPORT_UNSUPPORTED: 'VIDEO_HDR_EXPORT_UNSUPPORTED',
  GPU_UNAVAILABLE: 'VIDEO_GPU_UNAVAILABLE',
  COMPOSE_TEXT_FAILED: 'VIDEO_COMPOSE_TEXT_FAILED',
  COMPOSE_INTERNAL_ERROR: 'VIDEO_COMPOSE_INTERNAL_ERROR',
  MEMORY_BUDGET_EXCEEDED: 'VIDEO_MEMORY_BUDGET_EXCEEDED',
  CANCELLED: 'VIDEO_CANCELLED',
  INTERNAL_ERROR: 'VIDEO_INTERNAL_ERROR',
} as const;

export type VideoBufferErrorCodeValue =
  (typeof VideoBufferErrorCode)[keyof typeof VideoBufferErrorCode];

export type PipelineVideoBufferKind = 'offlineVideoBuffer' | 'liveVideoBuffer';

export type OfflineVideoBufferState = 'immutable';
export type LiveVideoBufferState = 'recording' | 'finished';

export interface VideoAudioTrackInfo {
  codec: string;
  decodable: boolean;
  sampleRate: number;
  channels: number;
  /** Start and length of the audio track on the clip's timeline (µs). */
  startUs: number;
  durationUs: number;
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
 * - { mode: 'maxDuration', maxMs }: a spool that keeps the newest `maxMs`
 *   (> 0) and deletes older data while recording (event `spoolOverflow`).
 * - { mode: 'path', directory }: a spool in `directory`, kept after release.
 */
export type VideoRetention =
  | 'session'
  | 'none'
  | { mode: 'maxDuration'; maxMs: number }
  | { mode: 'path'; directory: string };

export interface CreateEmptyLiveVideoBufferOptions {
  /** How much media the in-memory packet ring keeps, in ms (default 10 000). */
  ringMs?: number;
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

export interface CreateOfflineImageBufferFromVideoOptions {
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
 *   audio the buffer had dropped; `sampleIndex`, `mediaTimeUs`, `skippedUs`.
 *
 * `frameCount` is the frames the buffer holds in its timeline (as `getPipelineVideoBufferInfo`).
 */
export interface LiveVideoBufferEvent {
  type: LiveVideoBufferEventType;
  liveBufferId: string;
  frameCount?: number;
  totalFramesWritten?: number;
  liveEdgeUs?: number;
  /** `audioTapGap`: the tap's PCM sample at which the media time jumps. */
  sampleIndex?: number;
  /** `audioTapGap`: media time of PCM sample `sampleIndex`, in µs. */
  mediaTimeUs?: number;
  /** `audioTapGap`: how much audio is missing before `sampleIndex`, in µs. */
  skippedUs?: number;
}

/** Options of {@link createLiveAudioBufferFromLiveVideo}. */
export interface CreateLiveAudioBufferFromLiveVideoOptions {
  /** PCM rate of the tap. Omitted: 16000. `0`: the clip's audio rate. */
  targetSampleRateHz?: number;
  /**
   * In-memory ring of the tap's live AudioBuffer, in ms (its `ringMs`).
   * Omitted: the live AudioBuffer default (60 000).
   */
  ringMs?: number;
}

export interface ExportVideoFrameOptions {
  format?: 'jpeg' | 'png' | 'webp' | 'heic';
  /** Longest side of the still; the frame is rendered at that size. */
  maxSide?: number;
  quality?: number;
  encodePolicy?: import('../codec/types').CodecPolicy;
  decodePolicy?: import('../codec/types').CodecPolicy;
  /**
   * The composition the still comes from, as for `exportVideo`: `ptsUs` is
   * then a time on its output timeline, and the still is the frame an export
   * of the same options shows there (segments, blanks, overlays, rotation and
   * `maxSide` included). Without these, `ptsUs` is a time of the clip.
   */
  segments?: ExportVideoSegment[];
  fromUs?: number;
  toUs?: number;
  overlays?: ExportVideoOverlay[];
  /** Canvas, default fit and crop, as for `exportVideo`. */
  canvas?: ExportVideoCanvas;
  fit?: ExportVideoFit;
  crop?: ExportVideoCrop;
  /** Texts and captions drawn on the compositor, as for `exportVideo`. */
  texts?: import('./texts').VideoText[];
  /** Layers, as for `exportVideo`. */
  layers?: ExportVideoLayer[];
  /** The looks of the export (always SDR; `dynamicRange` does not apply). */
  colorOverride?: VideoColorOverride;
  lut?: VideoLut;
}

export interface RenderVideoThumbnailsOptions {
  /** Longest side of each thumbnail (default 160); the frames are rendered at that size. */
  maxSide?: number;
  decodePolicy?: import('../codec/types').CodecPolicy;
  /**
   * The composition the thumbnails come from, as for `exportVideoFrame`: the
   * times are then times on its output timeline. Without these they are times
   * of the clip. Overlays are not drawn on thumbnails.
   */
  segments?: ExportVideoSegment[];
  fromUs?: number;
  toUs?: number;
  /** Canvas, default fit and crop, as for `exportVideo`. */
  canvas?: ExportVideoCanvas;
  fit?: ExportVideoFit;
  crop?: ExportVideoCrop;
  /** Layers, as for `exportVideo` (a strip of a composition shows them). */
  layers?: ExportVideoLayer[];
  /** The looks of the export (always SDR; `dynamicRange` does not apply). */
  colorOverride?: VideoColorOverride;
  lut?: VideoLut;
}

/** One thumbnail of `renderVideoThumbnails`. */
export interface VideoThumbnailFrame {
  /** The time asked for. */
  timeUs: number;
  /** The output frame shown at that time (its start on the output timeline). */
  outPtsUs: number;
  /** The frame of the exported clip it shows; -1 for a blank, a still or another source. */
  sourceFrameIndex: number;
  sourcePtsUs: number;
}

export interface RenderVideoThumbnailsResult {
  /** One offline image buffer: frame i is the thumbnail of `timesUs[i]` (RGB). Release it when done. */
  image: import('../imagebuffer/types').OfflineImageBufferRef;
  width: number;
  height: number;
  frames: VideoThumbnailFrame[];
  /** The GPU, and how the decoded frames reached it. */
  renderer: string;
  decodePath: string;
  /** Wall time of the batch, ms. */
  renderMs: number;
}

export type VideoExportContainer = 'mp4' | 'mov' | 'mkv' | 'webm';
export type VideoExportCodec = 'h264' | 'hevc' | 'vp9';

/**
 * How a picture meets the canvas.
 * - `fill`: the picture covers the canvas and the overflow is cropped (the
 *   default once a `canvas`, `fit` or `crop` is given).
 * - `fit`: the whole picture fits inside the canvas, centred; the canvas
 *   background shows around it.
 */
export type ExportVideoFit = 'fill' | 'fit';

/** The part of the picture that is shown, see `ExportVideoClipSegment.crop`. */
export interface ExportVideoCrop {
  /** Centre of the visible part, 0..1 of the picture's width (default 0.5). */
  x?: number;
  /** Centre of the visible part, 0..1 of the picture's height (default 0.5). */
  y?: number;
  /** Magnification, 1..32 (1 = no zoom). */
  zoom: number;
}

/**
 * What fills the canvas where the picture does not.
 * - `{ blur: { radius } }`: a blurred copy of the same picture covering the
 *   canvas. `radius` is the Gaussian sigma as a fraction of the canvas's
 *   shorter side (0..0.25; 0.03 is a soft background), so it keeps its look
 *   at any `maxSide`.
 * - `{ color }`: a solid colour, `'#rgb'` or `'#rrggbb'` (sRGB; a solid canvas
 *   has no alpha). Default `'#000000'`.
 */
export type ExportVideoCanvasBackground =
  | { blur: { radius: number }; color?: never }
  | { color: string; blur?: never };

/**
 * The picture's frame: the exported video is `width` x `height` pixels
 * (each 1..16384, made even; `maxSide` then scales both). Without a canvas
 * the export has the upright size of the clip. A picture of another aspect is
 * placed by `fit` and `crop`; the blank segments are the background colour.
 */
export interface ExportVideoCanvas {
  width: number;
  height: number;
  background?: ExportVideoCanvasBackground;
}

/** The size an export of these options has, see `getExportOutputSize`. */
export interface ExportOutputSize {
  width: number;
  height: number;
}

/**
 * How the compositor reads a picture's signal.
 * - `sdr`: BT.709 / BT.601 / sRGB-style SDR video.
 * - `hlg`, `pq`: BT.2100 HDR (Dolby Vision 8.4 reads as its HLG base, 8.1 as HDR10).
 * - `appleLog`: Apple Log (Apple's white paper curve, BT.2020 primaries).
 * - `log`: a camera log whose curve the SDK does not implement (Apple Log 2;
 *   Samsung Log, whose white paper has no licence the SDK can use). Shown as
 *   stored; give it the maker's LUT with `inputSpace: 'source'`.
 * - `unknown`: a transfer the compositor cannot show (probe only).
 */
export type VideoColorCurve =
  | 'sdr'
  | 'hlg'
  | 'pq'
  | 'appleLog'
  | 'log'
  | 'unknown';

/** The colour of a video file (`probeVideo(...).color`). */
export interface VideoProbeColor {
  /** ITU-T H.273 codes as declared (container, else the HEVC VUI); 2 = unspecified. */
  primaries: number;
  transfer: number;
  matrix: number;
  /** 0 unspecified, 1 limited, 2 full. */
  range: number;
  /** What the compositor reads it as (see `VideoColorCurve`). */
  curve: VideoColorCurve;
  /** Bits per luma sample of the stream (8 or 10). */
  bitDepth: number;
  /** A Dolby Vision configuration record: the RPU is dropped, the base layer is shown. */
  dolbyVision?: { profile: number; level: number; compatibility: number };
  /** SMPTE ST 2086 mastering display (cd/m2). */
  masteringDisplay?: { maxLuminance: number; minLuminance: number };
  /** CTA-861.3 content light level (cd/m2). */
  contentLight?: { maxCll: number; maxFall: number };
}

/**
 * `colorOverride`: what the file says about its colour is replaced, for
 * wrongly tagged clips and log footage tagged as Rec.709 (for example Samsung
 * Log: `{ curve: 'log' }` with the maker's LUT).
 */
export interface VideoColorOverride {
  curve?: Exclude<VideoColorCurve, 'unknown'>;
  /** ITU-T H.273 primaries: 1 BT.709, 5 / 6 BT.601, 9 BT.2020, 11 DCI-P3, 12 Display P3. */
  primaries?: number;
}

/**
 * A `.cube` LUT (1D, 3D or both; up to 65^3; DOMAIN_MIN / MAX and
 * Resolve's input ranges). The SDK bundles no looks.
 * `inputSpace` is what the LUT reads:
 * - `rec709` (default): the picture rendered to SDR Rec.709 (HDR tone mapped
 *   first). With `dynamicRange: 'keepHdr'` the result is lifted back to HDR by
 *   the inverse tone map.
 * - `appleLog`: the Apple Log signal (Apple's LUTs; the source must be Apple Log).
 * - `linear`: linear light in BT.709 primaries, 1.0 = 203 cd/m2 (BT.2408
 *   reference white); the file's domain sets the range above 1.
 * - `source`: the signal as stored (a camera maker's log LUT).
 * The output of `rec709` / `appleLog` / `source` LUTs is SDR Rec.709; of
 * `linear` LUTs the same linear space. `strength` 0..1 blends with the picture
 * without the LUT (default 1).
 */
export interface VideoLut {
  source: import('../fileio/types').FileSource;
  strength?: number;
  inputSpace?: 'rec709' | 'appleLog' | 'linear' | 'source';
}

/** The colour look of a segment or a layer. */
export interface VideoColorLook {
  colorOverride?: VideoColorOverride;
  lut?: VideoLut;
}

/**
 * Output: `sdr` (default) tone maps HDR and Log clips to 8-bit BT.709
 * with our own operator (BT.2390 EETF on the largest channel; BT.2020 ->
 * BT.709 keeps colours inside BT.709 as they are and moves the others
 * towards grey to its edge). `keepHdr` writes 10-bit HEVC Main10,
 * BT.2020, HLG or PQ (`hdrFormat`, default: the main clip's own), with the
 * colour tags, `colr`, and for PQ the mastering display and content light
 * level; see `getHdrExportSupport()`.
 */
export type VideoDynamicRange = 'sdr' | 'keepHdr';

/** What this device can export with `dynamicRange: 'keepHdr'`. */
export interface HdrExportSupport {
  hlg: boolean;
  pq: boolean;
  /** Dolby Vision 8.4 regenerated from the picture (`dolbyVision: 'regenerate'`; Apple only). */
  dolbyVision: boolean;
  /** The encoder a keep-HDR HLG export would use (`''` when `hlg` is false). */
  hlgEncoder: string;
  /** The encoder a keep-HDR PQ export would use (`''` when `pq` is false). It can differ from `hlgEncoder`. */
  pqEncoder: string;
  /** What decided it, or why there is no encoder. */
  reason: string;
}

/** What `probeVideo` reads from a file without opening a buffer. */
export interface VideoProbe {
  /** Upright size: what the picture looks like after the rotation. */
  displayWidth: number;
  displayHeight: number;
  /** Clockwise rotation the player applies: 0, 90, 180 or 270. */
  rotation: number;
  /** The colour description the file declares and how the compositor reads it. */
  color: VideoProbeColor;
  /** Size of the coded frames, before the rotation. */
  codedWidth: number;
  codedHeight: number;
}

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
  durationUs?: never;
  /**
   * A range of another video instead of the exported clip (`fromUs` /
   * `toUs` are then on that video's timeline). Default: the exported clip.
   * The output keeps the exported clip's frame rate and, without a canvas,
   * its size; another video fills the frame (`fit: 'fill'`) unless `fit`
   * says otherwise. Its sound comes along like the clip's.
   */
  source?: ExportVideoVideoSource;
  /**
   * Zoom into the picture: the visible part is `1 / zoom` of the picture (or
   * of the canvas-aspect window of it with `fit: 'fill'`), centred on (`x`,
   * `y`) as fractions of the picture (default 0.5) and kept inside it.
   * Overrides `ExportVideoOptions.crop`.
   */
  crop?: ExportVideoCrop;
  /** How the picture meets the canvas, see `ExportVideoFit`. Overrides `ExportVideoOptions.fit`. */
  fit?: ExportVideoFit;
  /** Overrides `ExportVideoOptions.colorOverride` for this segment. */
  colorOverride?: VideoColorOverride;
  /** Overrides `ExportVideoOptions.lut` for this segment (`null`: none). */
  lut?: VideoLut | null;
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
  durationUs?: never;
  source?: never;
  crop?: never;
  fit?: never;
}

/**
 * An image shown for `durationUs` (µs, > 0), rounded to whole output
 * frames like a blank; silent with `audio: { source: 'track' }`. The image
 * meets the frame like a clip segment (`fit`, `crop`; default `fill`).
 */
export interface ExportVideoStillSegment {
  durationUs: number;
  source: ExportVideoImageSource;
  fromUs?: never;
  toUs?: never;
  blankUs?: never;
  crop?: ExportVideoCrop;
  fit?: ExportVideoFit;
}

/** One entry of the output timeline: a clip range, a blank or a still image. */
export type ExportVideoSegment =
  | ExportVideoClipSegment
  | ExportVideoBlankSegment
  | ExportVideoStillSegment;

/**
 * A video of a composition: a file, opened natively for the call
 * (for a preview: for the player's lifetime), or an offline VideoBuffer the
 * app already opened. Each video decodes in a session of its own; how many run
 * at once is `getMaxConcurrentVideoDecoders`.
 */
export type ExportVideoVideoSource = {
  video:
    | import('../fileio/types').FileSource
    | import('./index').OfflineVideoBufferIdSource;
  image?: never;
};

/**
 * An image of a composition: JPEG, PNG, HEIC, WebP, … decoded
 * natively (Android `ImageDecoder` / `BitmapFactory`, iOS ImageIO) with its
 * EXIF orientation applied, straight into a texture.
 */
export type ExportVideoImageSource = {
  image: import('../fileio/types').FileSource;
  video?: never;
};

/** Where a layer's box sits: fractions of the output frame. */
export interface ExportVideoLayerBox {
  /** Centre, fractions of the frame's width / height. */
  cx: number;
  cy: number;
  /** Width, a fraction of the frame's width (> 0, at most 4). The height follows the cropped picture's aspect. */
  w: number;
  /** Clockwise, degrees, about the centre. Default 0. */
  rotation?: number;
}

/**
 * The part of a layer's picture shown (`ExportVideoLayer.sourceRect`): a
 * rectangle of the upright picture, its corner `x`, `y` and its size `w`, `h`
 * as fractions of the picture. Its aspect sets the height of the layer's box.
 */
export interface ExportVideoSourceRect {
  x: number;
  y: number;
  w: number;
  h: number;
}

/**
 * A video or an image drawn over the segments for `[fromUs, toUs)` of the
 * output timeline. Layouts (side by side, grids, picture in picture) are boxes
 * the app computes. Layers draw above the segment's picture in order of `z`
 * (lower first; equal `z` keeps the list order), below `overlays`; `texts` are
 * drawn above everything.
 */
export interface ExportVideoLayer {
  source: ExportVideoVideoSource | ExportVideoImageSource;
  fromUs: number;
  toUs: number;
  /**
   * Video: the time of the source shown at `fromUs` (default 0). Output time t
   * shows the source frame nearest to `sourceInUs + (t - fromUs)`; past the
   * source's last frame that frame stays.
   */
  sourceInUs?: number;
  box: ExportVideoLayerBox;
  /** Default: the whole picture. `shape: 'circle'` narrows it to its centred square. */
  sourceRect?: ExportVideoSourceRect;
  /**
   * `rect` (default; straight edges on whole pixels, so boxes that touch meet
   * without a seam), `round` (corners of `cornerRadius`), `circle` (the
   * largest circle in the box). Edges are anti-aliased.
   */
  shape?: 'rect' | 'round' | 'circle';
  /** `round`: a fraction of the box's shorter side, 0..0.5. */
  cornerRadius?: number;
  /** A band inside the edge: `width` a fraction of the frame's shorter side (0..0.5), `color` `#rgb`, `#rgba`, `#rrggbb` or `#rrggbbaa`. */
  border?: { width: number; color: string };
  /** 0..1, default 1. */
  opacity?: number;
  /** Drawing order among layers: an integer, default 0. */
  z?: number;
  /**
   * Video: the gain of its sound in the mix with `audio: { source: 'track' }`
   * (0..4, default 1; 0 = silent). Ignored for images and other `audio` sources.
   */
  volume?: number;
  /** The layer's own colour (not inherited from the options). */
  colorOverride?: VideoColorOverride;
  lut?: VideoLut;
}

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

/**
 * What `exportVideo` is doing when it reports progress. `paused`: the GPU is
 * not available (iOS: the app left the foreground; the export waits);
 * `resumed`: it runs again.
 */
export type ExportVideoPhase =
  | 'audio'
  | 'video'
  | 'finishing'
  | 'paused'
  | 'resumed';

/** What an export ran on, returned with its file (`ExportVideoResult.report`). */
export interface ExportVideoReport {
  /** The compositor's GPU backend and device, e.g. `gles3 <GL renderer>`, `metal <GPU name>`. */
  renderer: string;
  /** How decoded frames reached the GPU: `surface-texture`, `yuv-target`, `pixel-buffer`, `upload`. */
  decodePath: string;
  /** The encoder's input: `surface`, `pixel-buffer-pool` or `buffers` (read back). */
  encoderInput: string;
  encoderInputReason: string;
  /** What the encoder colour probe decided (Android Surface encoders). */
  colorPlan: string;
  /** The colour description written into the stream and the container (ITU-T H.273 codes; range 1 limited, 2 full). */
  color: {
    primaries: number;
    transfer: number;
    matrix: number;
    range: number;
  };
  /** What the file is: `sdr`, `hlg` or `pq`, at `bitDepth` bits. */
  dynamicRange: 'sdr' | 'hlg' | 'pq';
  bitDepth: number;
  /** Dolby Vision written: `none` or `8.4`. */
  dolbyVision: string;
  /** Static HDR metadata written (PQ). */
  masteringDisplay?: { maxLuminance: number; minLuminance: number };
  contentLight?: { maxCll: number; maxFall: number };
  width: number;
  height: number;
  durationUs: number;
  frames: number;
  /** Picture time (decode, compose, encode, mux), ms. */
  videoMs: number;
  /** Before the first frame (GPU, decoder, colour probes, encoder), ms. */
  setupMs: number;
  /** Recording frames on the GPU; waiting for a free encoder slot; binding decoded frames (ms). */
  renderMs: number;
  encoderWaitMs: number;
  bindMs: number;
  /** Frames the export waited for from the decoder. */
  decodeWaits: number;
  decodedFrames: number;
  /** Video decoders open at once at the peak (one per video shown together). */
  decoders: number;
  decoderSeeks: number;
  configAfterFrames: number;
  configByFlush: boolean;
  /** Times the export paused (iOS background). */
  pauses: number;
}

/** The exported file, with what the export ran on. */
export type ExportVideoResult = import('../fileio/types').ResolvedFileRef & {
  report?: ExportVideoReport;
};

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
  /**
   * The frame of the picture: size and background. See
   * `ExportVideoCanvas`; `getExportOutputSize` tells the resulting size.
   */
  canvas?: ExportVideoCanvas;
  /** Default `fit` of the clip segments (`fill` when a canvas or crop is set). */
  fit?: ExportVideoFit;
  /** Default `crop` of the clip segments. */
  crop?: ExportVideoCrop;
  decodePolicy?: import('../codec/types').CodecPolicy;
  encodePolicy?: import('../codec/types').CodecPolicy;
  /** Sound of the file. Default `{ source: 'track' }`. */
  audio?: ExportVideoAudio;
  /** Images blended over the picture before encoding (e.g. burned-in captions). */
  overlays?: ExportVideoOverlay[];
  /** Videos and images over the segments (picture in picture, side by side, grids). */
  layers?: ExportVideoLayer[];
  /**
   * The default colour look of every clip segment (a segment's own
   * `colorOverride` / `lut` wins). Layers carry their own.
   */
  colorOverride?: VideoColorOverride;
  lut?: VideoLut;
  /**
   * `sdr` (default; HDR and Log tone mapped) or `keepHdr` (10-bit HEVC,
   * see `VideoDynamicRange`). Without an encoder that writes it the export
   * fails with `VIDEO_HDR_EXPORT_UNSUPPORTED` (see `getHdrExportSupport()`).
   */
  dynamicRange?: VideoDynamicRange;
  /** With `keepHdr`: `hlg` or `pq` (default: the main clip's own; HLG for Apple Log and Dolby Vision 8.4). */
  hdrFormat?: 'hlg' | 'pq';
  /**
   * Dolby Vision of the source is always dropped (its base layer is
   * shown). `regenerate` (keep-HDR HLG, Apple, `getHdrExportSupport().dolbyVision`)
   * writes Dolby Vision 8.4 metadata VideoToolbox derives from the picture.
   */
  dolbyVision?: 'drop' | 'regenerate';
  /**
   * Texts and captions burned into the picture: laid out and drawn
   * natively on the GPU compositor, so the preview (`createVideoPreviewPlayer`
   * `texts`) shows the same picture. Word highlighting follows `words[]`.
   * Times are on the output timeline.
   */
  texts?: import('./texts').VideoText[];
  /** Switchable subtitle tracks written into the file. */
  textTracks?: ExportVideoTextTrack[];
  /**
   * iOS: let the export go on in the background. iOS runs no GPU work in the
   * background, so by default an export pauses (`paused` progress) when the
   * app leaves the foreground and goes on when it returns. With this, iOS 26+
   * submits a `BGContinuedProcessingTask` (with GPU resources where the device
   * supports it) that shows the export's progress and keeps it running.
   * `identifier` must be listed in the app's Info.plist under
   * `BGTaskSchedulerPermittedIdentifiers` (a wildcard like
   * `com.example.app.export.*` is fine). Ignored on Android and below iOS 26.
   */
  background?: { identifier: string; title?: string; subtitle?: string };
  onProgress?: (e: ExportVideoProgress) => void;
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

export interface CreateOfflineAudioBufferFromVideoOptions {
  targetSampleRateHz?: number;
  /** Start of the copied range on the clip's timeline (µs). Default: 0. */
  fromUs?: number;
  /** End of the copied range (µs, exclusive, > `fromUs`). Default: the end of the audio. */
  toUs?: number;
  /** `decodedUs`: audio decoded so far, from the start of the track (µs). */
  onProgress?: (e: { percent: number; decodedUs: number }) => void;
  signal?: AbortSignal;
}

export interface VideoAudioExtractResult {
  audio: import('../audiobuffer/types').OfflineAudioBufferRef;
  /** Where the extracted audio starts on the clip's timeline (µs). */
  mediaStartUs: number;
  sourceCodec: string;
  sourceSampleRate: number;
  sourceChannels: number;
}
