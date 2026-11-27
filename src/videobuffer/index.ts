/**
 * Pipeline video buffers — public API for react-native-sherpa-onnx/videobuffer.
 */

import {
  NativeEventEmitter,
  NativeModules,
  TurboModuleRegistry,
} from 'react-native';
import type { Spec } from '../NativeSherpaOnnx';
import type { OfflineImageBufferRef } from '../imagebuffer/types';
import {
  exportOfflineImageBufferFrame,
  getOfflineImageBufferInfo,
  releasePipelineImageBuffer,
} from '../imagebuffer';
import { normalizeVideoTexts } from './texts';
import type { CodecDecision } from '../codec/types';
import {
  assertFileDestinationSupportedOnPlatform,
  assertFileSourceSupportedOnPlatform,
} from '../fileio/platformValidation';
import type {
  FileDestination,
  FileSource,
  ResolvedFileRef,
} from '../fileio/types';
import type {
  LiveAudioBufferRef,
  OfflineAudioBufferRef,
} from '../audiobuffer/types';
import { createAudioMixer } from '../audiomix';
import {
  buildFraming,
  canvasColorOf,
  normalizeCrop,
  normalizeFit,
} from './framing';
import { prepareColor, type PreparedColor } from './color';
import {
  normalizeCompositionSource,
  normalizeExportLayers,
  prepareComposition,
  type PreparedComposition,
} from './layers';
import type { AudioMixer, MixPlan } from '../audiomix/types';
import {
  createEmptyLiveAudioBuffer,
  finalizeLiveAudioBuffer,
  releasePipelineAudioBuffer,
  resolvePipelineAudioBufferId,
} from '../audiobuffer';
import type {
  CreateEmptyLiveVideoBufferOptions,
  CreateLiveAudioBufferFromLiveVideoOptions,
  CreateOfflineAudioBufferFromVideoOptions,
  CreateOfflineImageBufferFromVideoOptions,
  CreateOfflineVideoBufferFromFileOptions,
  ExportOutputSize,
  ExportVideoAudio,
  ExportVideoClipSegment,
  ExportVideoFrameOptions,
  ExportVideoOptions,
  ExportVideoOverlay,
  ExportVideoPhase,
  ExportVideoReport,
  ExportVideoResult,
  ExportVideoSegment,
  ExportVideoTextCodec,
  ExportVideoTextTrack,
  IngestFileToLiveOptions,
  LiveVideoBufferEvent,
  LiveVideoBufferFinishedRef,
  LiveVideoBufferHandleFinished,
  LiveVideoBufferHandleRecording,
  LiveVideoBufferIdSource,
  LiveVideoBufferInfo,
  LiveVideoBufferRef,
  OfflineVideoBufferHandle,
  OfflineVideoBufferIdSource,
  OfflineVideoBufferInfo,
  OfflineVideoBufferRef,
  PipelineVideoBufferIdSource,
  PipelineVideoBufferInfo,
  RenderVideoThumbnailsOptions,
  RenderVideoThumbnailsResult,
  VideoAudioExtractResult,
  VideoExportCodec,
  VideoExportContainer,
  VideoFileContainerProbe,
  VideoFileDurationProbe,
  VideoProbe,
  VideoColorCurve,
  VideoProbeColor,
  HdrExportSupport,
} from './types';
import { sdkError } from '../sdkError';

let extractOpId = 0;
let exportOpId = 0;
let imageFromVideoOpId = 0;

const VIDEO_EXPORT_FORMATS: readonly VideoExportContainer[] = [
  'mp4',
  'mov',
  'mkv',
  'webm',
];
const VIDEO_EXPORT_CODECS: readonly VideoExportCodec[] = [
  'h264',
  'hevc',
  'vp9',
];

function parseResolvedFileRef(result: {
  outputKind: string;
  outputPath: string;
}): ResolvedFileRef {
  if (result.outputKind === 'contentUri') {
    return { kind: 'contentUri', uri: result.outputPath };
  }
  return { kind: 'fs', path: result.outputPath };
}

const getNative = (): Spec =>
  TurboModuleRegistry.getEnforcing<Spec>('SherpaOnnx');

const OFFLINE_ID =
  /^vid_off_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;
const LIVE_ID =
  /^vid_live_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$/;

function asStringId(source: unknown, label: string): string {
  if (typeof source === 'string') {
    return source;
  }
  if (source && typeof source === 'object') {
    if (
      'bufferId' in source &&
      typeof (source as { bufferId: unknown }).bufferId === 'string'
    ) {
      return (source as { bufferId: string }).bufferId;
    }
    if ('info' in source) {
      const info = (source as { info?: { bufferId?: unknown } }).info;
      if (info && typeof info.bufferId === 'string') {
        return info.bufferId;
      }
    }
  }
  throw sdkError('VIDEO_INVALID_ARGUMENT', `invalid ${label}`);
}

/**
 * Resolve an offline (or finished live) video buffer id.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — missing or malformed `vid_off_*` / `vid_live_*` id.
 */
export function resolveOfflineVideoBufferId(
  source: OfflineVideoBufferIdSource
): string {
  const id = asStringId(source, 'offline video buffer');
  if (!OFFLINE_ID.test(id) && !LIVE_ID.test(id)) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      `malformed video buffer id: ${id}`
    );
  }
  return id;
}

/**
 * Resolve a live video buffer id.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — missing or malformed `vid_live_*` id.
 */
export function resolveLiveVideoBufferId(
  source: LiveVideoBufferIdSource
): string {
  const id = asStringId(source, 'live video buffer');
  if (!LIVE_ID.test(id)) {
    throw sdkError('VIDEO_INVALID_ARGUMENT', `malformed live video id: ${id}`);
  }
  return id;
}

/**
 * Resolve an offline or live video buffer id.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — missing or malformed `vid_off_*` / `vid_live_*` id.
 */
export function resolvePipelineVideoBufferId(
  source: PipelineVideoBufferIdSource
): string {
  const id = asStringId(source, 'pipeline video buffer');
  if (!OFFLINE_ID.test(id) && !LIVE_ID.test(id)) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      `malformed video buffer id: ${id}`
    );
  }
  return id;
}

function parseCodecDecision(raw?: string): CodecDecision | undefined {
  if (typeof raw !== 'string' || raw.length === 0) return undefined;
  try {
    const d = JSON.parse(raw) as CodecDecision;
    if (!d || typeof d.provider !== 'string') return undefined;
    return d;
  } catch {
    return undefined;
  }
}

function mapAudio(raw: {
  audioCodec?: string;
  audioDecodable?: string;
  audioSampleRate?: number;
  audioChannels?: number;
  audioStartUs?: number;
  audioDurationUs?: number;
}): import('./types').VideoAudioTrackInfo | null {
  if (!raw.audioCodec) return null;
  return {
    codec: raw.audioCodec,
    decodable: raw.audioDecodable === 'true',
    sampleRate: raw.audioSampleRate ?? 0,
    channels: raw.audioChannels ?? 0,
    startUs: raw.audioStartUs ?? 0,
    durationUs: raw.audioDurationUs ?? 0,
  };
}

function mapInfo(raw: {
  bufferId: string;
  kind: string;
  state: string;
  frameCount: number;
  liveEdgeUs?: number;
  totalFramesWritten?: number;
  ringEvictedFrames?: number;
  hasActiveSpool?: string;
  seekableStartUs?: number;
  seekableEndUs?: number;
  audioCodec?: string;
  audioDecodable?: string;
  audioSampleRate?: number;
  audioChannels?: number;
  audioStartUs?: number;
  audioDurationUs?: number;
  errorCode?: string;
  errorMessage?: string;
  decoder?: string;
}): PipelineVideoBufferInfo {
  if (raw.errorCode) {
    throw sdkError(raw.errorCode, raw.errorMessage ?? '');
  }
  const audio = mapAudio(raw);
  if (raw.kind === 'liveVideoBuffer') {
    const info: LiveVideoBufferInfo = {
      bufferId: raw.bufferId,
      kind: 'liveVideoBuffer',
      state: raw.state === 'finished' ? 'finished' : 'recording',
      frameCount: raw.frameCount ?? 0,
      totalFramesWritten: raw.totalFramesWritten ?? 0,
      ringEvictedFrames: raw.ringEvictedFrames ?? 0,
      hasActiveSpool: raw.hasActiveSpool === 'true',
      liveEdgeUs: raw.liveEdgeUs,
      seekableStartUs: raw.seekableStartUs,
      seekableEndUs: raw.seekableEndUs,
      audio,
      decoder: parseCodecDecision(raw.decoder),
    };
    return info;
  }
  const info: OfflineVideoBufferInfo = {
    bufferId: raw.bufferId,
    kind: 'offlineVideoBuffer',
    state: 'immutable',
    frameCount: raw.frameCount ?? 0,
    seekableStartUs: raw.seekableStartUs,
    seekableEndUs: raw.seekableEndUs,
    audio,
    decoder: parseCodecDecision(raw.decoder),
  };
  return info;
}

function assertFileSource(source: FileSource): void {
  if (
    !source ||
    typeof source !== 'object' ||
    typeof (source as FileSource).kind !== 'string'
  ) {
    throw sdkError('VIDEO_INVALID_ARGUMENT', 'source must be a FileSource');
  }
}

/**
 * Probe clip duration without opening a buffer. Native failures return `null`.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — `source` is not a `FileSource`.
 */
export async function probeVideoFileDuration(
  source: FileSource
): Promise<VideoFileDurationProbe | null> {
  assertFileSource(source);
  try {
    const result = await getNative().probeVideoFileDuration(source as Object);
    if (
      !result ||
      typeof result.durationUs !== 'number' ||
      !Number.isFinite(result.durationUs) ||
      result.durationUs <= 0
    ) {
      return null;
    }
    return {
      durationUs: result.durationUs,
      isExact: Boolean(result.isExact),
    };
  } catch {
    return null;
  }
}

/**
 * Probe container/codec without opening a buffer. Native failures return `null`.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — `source` is not a `FileSource`.
 */
export async function probeVideoFileContainer(
  source: FileSource
): Promise<VideoFileContainerProbe | null> {
  assertFileSource(source);
  try {
    const result = await getNative().probeVideoFileContainer(source as Object);
    const inputFormatName = result?.inputFormatName?.trim();
    const codecName = result?.codecName?.trim();
    if (!inputFormatName || !codecName) {
      return null;
    }
    const codedWidth =
      typeof result.codedWidth === 'number' ? result.codedWidth : 0;
    const codedHeight =
      typeof result.codedHeight === 'number' ? result.codedHeight : 0;
    const audio = result.audioCodecName?.trim();
    const probe: VideoFileContainerProbe = {
      inputFormatName,
      codecName,
      codedWidth,
      codedHeight,
    };
    if (audio) {
      probe.audioCodecName = audio;
    }
    if (__DEV__) {
      console.log(
        '[SherpaOnnx:video] probeContainer',
        probe.inputFormatName,
        probe.codecName,
        `${probe.codedWidth}x${probe.codedHeight}`
      );
    }
    return probe;
  } catch {
    return null;
  }
}

const PROBE_CURVES: readonly VideoColorCurve[] = [
  'sdr',
  'hlg',
  'pq',
  'appleLog',
  'log',
  'unknown',
];

/** @internal the probe's colour: H.273 codes plus the native E25 extras (`colorJson`). */
export function parseProbeColor(
  color: Record<string, unknown>,
  extrasJson: unknown
): VideoProbeColor {
  let x: Record<string, unknown> = {};
  if (typeof extrasJson === 'string' && extrasJson.length > 0) {
    try {
      x = JSON.parse(extrasJson) as Record<string, unknown>;
    } catch {
      x = {};
    }
  }
  const transfer = Number(color.transfer ?? 2);
  // Without the native extras (an older bridge), the curve the H.273 code names.
  const fromTransfer: VideoColorCurve =
    transfer === 16
      ? 'pq'
      : transfer === 18
      ? 'hlg'
      : [1, 2, 6, 7, 13, 14, 15].includes(transfer)
      ? 'sdr'
      : 'unknown';
  const curve = PROBE_CURVES.includes(x.curve as VideoColorCurve)
    ? (x.curve as VideoColorCurve)
    : fromTransfer;
  const out: VideoProbeColor = {
    primaries: Number(color.primaries ?? 2),
    transfer: Number(color.transfer ?? 2),
    matrix: Number(color.matrix ?? 2),
    range: Number(color.range ?? 0),
    curve,
    bitDepth: typeof x.bitDepth === 'number' ? x.bitDepth : 8,
  };
  if (x.dolbyVision && typeof x.dolbyVision === 'object') {
    out.dolbyVision = x.dolbyVision as VideoProbeColor['dolbyVision'];
  }
  if (x.masteringDisplay && typeof x.masteringDisplay === 'object') {
    out.masteringDisplay =
      x.masteringDisplay as VideoProbeColor['masteringDisplay'];
  }
  if (x.contentLight && typeof x.contentLight === 'object') {
    out.contentLight = x.contentLight as VideoProbeColor['contentLight'];
  }
  return out;
}

/**
 * E25: what `exportVideo({ dynamicRange: 'keepHdr' })` can write on this
 * device, from the export's own encoder decision: Android needs an HEVC
 * encoder with `FEATURE_HdrEditing` and a Main10 profile (API 33+); Apple a
 * VideoToolbox HEVC Main10 session. `dolbyVision`: Dolby Vision 8.4
 * regeneration (Apple, iOS 18+, where VideoToolbox writes the RPU). Grey out
 * "Keep HDR" where `hlg` and `pq` are false.
 */
export async function getHdrExportSupport(): Promise<HdrExportSupport> {
  const raw = (await getNative().getHdrExportSupport()) as Record<
    string,
    unknown
  >;
  return {
    hlg: Boolean(raw.hlg),
    pq: Boolean(raw.pq),
    dolbyVision: Boolean(raw.dolbyVision),
    hlgEncoder: typeof raw.hlgEncoder === 'string' ? raw.hlgEncoder : '',
    pqEncoder: typeof raw.pqEncoder === 'string' ? raw.pqEncoder : '',
    reason: typeof raw.reason === 'string' ? raw.reason : '',
  };
}

/**
 * What a video file looks like to a player, without opening a buffer: the
 * upright size, the rotation, the colour description (E23). Use it to choose
 * a canvas before the clip is opened.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — `source` is not a `FileSource`.
 * @throws {Error} `VIDEO_CONTAINER_UNSUPPORTED` / `VIDEO_NO_VIDEO_TRACK` / `VIDEO_FILE_CORRUPT` — not a readable video.
 */
export async function probeVideo(source: FileSource): Promise<VideoProbe> {
  assertFileSource(source);
  const raw = await getNative().probeVideoFileContainer(source as Object);
  const num = (v: unknown, name: string): number => {
    if (typeof v !== 'number' || !Number.isFinite(v)) {
      throw sdkError('VIDEO_INTERNAL_ERROR', `probe result without ${name}`);
    }
    return v;
  };
  const color = (raw.color ?? {}) as Record<string, unknown>;
  return {
    displayWidth: num(raw.displayWidth, 'displayWidth'),
    displayHeight: num(raw.displayHeight, 'displayHeight'),
    rotation: num(raw.rotation, 'rotation'),
    color: parseProbeColor(color, raw.colorJson),
    codedWidth: num(raw.codedWidth, 'codedWidth'),
    codedHeight: num(raw.codedHeight, 'codedHeight'),
  };
}

/** `fromUs` / `toUs` of an export, a still or a thumbnail batch: finite, >= 0, `toUs` after `fromUs`. */
function assertTimeRange(
  fromUs: number | undefined,
  toUs: number | undefined
): void {
  if (fromUs !== undefined && (!Number.isFinite(fromUs) || fromUs < 0)) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'fromUs must be a finite number >= 0'
    );
  }
  if (toUs !== undefined && (!Number.isFinite(toUs) || toUs < 0)) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'toUs must be a finite number >= 0'
    );
  }
  if (fromUs !== undefined && toUs !== undefined && toUs <= fromUs) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'toUs must be greater than fromUs'
    );
  }
}

/** `maxSide` (0 = the source size) of an export, a still or a thumbnail batch; returns it. */
function assertMaxSide(maxSide: number | undefined, fallback = 0): number {
  const value = maxSide ?? fallback;
  if (!Number.isFinite(value) || value < 0) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'maxSide must be a finite number >= 0'
    );
  }
  return value;
}

/**
 * The size of the file an export (or a still, or a thumbnail at `maxSide`)
 * of these options has: the canvas, or the clip's upright size, scaled to
 * `maxSide` and made even (E23). The same native function that sizes the
 * export, so it matches `ffprobe` of the result.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — malformed id or canvas.
 * @throws {Error} `VIDEO_BUFFER_NOT_FOUND` — buffer was released.
 */
export async function getExportOutputSize(
  video: OfflineVideoBufferIdSource,
  options?: Pick<ExportVideoOptions, 'maxSide' | 'canvas'>
): Promise<ExportOutputSize> {
  const maxSide = options?.maxSide ?? 0;
  if (!Number.isFinite(maxSide) || maxSide < 0) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'maxSide must be a finite number >= 0'
    );
  }
  const raw = await getNative().getExportOutputSize(
    resolveOfflineVideoBufferId(video),
    {
      maxSide: Math.trunc(maxSide),
      framing: buildFraming({ canvas: options?.canvas }, undefined),
      canvasColor: canvasColorOf(options?.canvas),
    }
  );
  return { width: Number(raw.width), height: Number(raw.height) };
}

/** A video stream the decoder budget is asked about (default H.264 1280x720 at 30 fps). */
export type VideoDecodeStream = {
  codec?: VideoExportCodec | 'av1';
  width?: number;
  height?: number;
  fps?: number;
};

/** How many decoders of a stream this device runs at once, and what limits it (E24). */
export type VideoDecoderBudget = {
  /** `getMaxConcurrentVideoDecoders`: hardware + software, within the memory budget (at least 1). */
  max: number;
  /** Hardware decoders: the platform's instances, and its sustained rate at that size over the stream's fps. */
  hardware: number;
  /** Software (FFmpeg) decoders of that size, by CPU cores. */
  software: number;
  /** Decoders of that size the memory budget holds. */
  byMemory: number;
  bytesPerDecoder: number;
  memoryBudgetBytes: number;
  /** `hardware+software`, `memory` or `minimum`. */
  limitedBy: string;
  /**
   * What the platform declares for its best hardware decoder of the codec at
   * that size: instances and the frame rate it sustains (Android: the vendor's
   * measured rates, else the performance points, else the declared block rate;
   * iOS: a table by RAM).
   */
  capacity: {
    present: boolean;
    instances: number;
    fps: number;
    source: string;
  };
};

function decodeStreamOptions(stream: VideoDecodeStream | undefined): {
  codec: string;
  width: number;
  height: number;
  fps: number;
} {
  const s = stream ?? {};
  const out = {
    codec: s.codec ?? 'h264',
    width: s.width ?? 1280,
    height: s.height ?? 720,
    fps: s.fps ?? 30,
  };
  if (!['h264', 'hevc', 'vp9', 'av1'].includes(out.codec)) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      "codec must be 'h264', 'hevc', 'vp9' or 'av1'"
    );
  }
  for (const [k, v] of [
    ['width', out.width],
    ['height', out.height],
    ['fps', out.fps],
  ] as const) {
    if (!Number.isFinite(v) || v <= 0) {
      throw sdkError('VIDEO_INVALID_ARGUMENT', `${k} must be a number > 0`);
    }
  }
  return out;
}

/**
 * E24: the decoder budget for a stream (see `VideoDecoderBudget`). Every
 * composition with layers or several videos decodes under it: a composition
 * that needs more decoders at once fails with `VIDEO_DECODER_BUDGET_EXCEEDED`
 * before its first frame.
 */
export async function getVideoDecoderBudget(
  stream?: VideoDecodeStream
): Promise<VideoDecoderBudget> {
  const raw = (await getNative().getMaxConcurrentVideoDecoders(
    decodeStreamOptions(stream)
  )) as VideoDecoderBudget;
  return {
    max: Number(raw.max),
    hardware: Number(raw.hardware),
    software: Number(raw.software),
    byMemory: Number(raw.byMemory),
    bytesPerDecoder: Number(raw.bytesPerDecoder),
    memoryBudgetBytes: Number(raw.memoryBudgetBytes),
    limitedBy: String(raw.limitedBy),
    capacity: {
      present: Boolean(raw.capacity?.present),
      instances: Number(raw.capacity?.instances ?? 0),
      fps: Number(raw.capacity?.fps ?? 0),
      source: String(raw.capacity?.source ?? ''),
    },
  };
}

/**
 * E24: how many videos of `stream` (default H.264 1280x720 at 30 fps) this
 * device decodes at once: the videos a composition can show together (the
 * clip's segment plus video layers). Layouts with more need smaller or fewer
 * videos.
 */
export async function getMaxConcurrentVideoDecoders(
  stream?: VideoDecodeStream
): Promise<number> {
  return (await getVideoDecoderBudget(stream)).max;
}

/**
 * Open an immutable offline video buffer from a file.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — `source` is not a `FileSource`.
 * @throws {Error} `VIDEO_FFMPEG_DISABLED` — FFmpeg is compiled out.
 * @throws {Error} `VIDEO_CONTAINER_UNSUPPORTED` — container is not in the v1 set.
 * @throws {Error} `VIDEO_NO_VIDEO_TRACK` — audio-only file.
 * @throws {Error} `VIDEO_CODEC_UNSUPPORTED` — video codec is not H.264/HEVC/VP9.
 * @throws {Error} `VIDEO_FILE_CORRUPT` — demux or index failed.
 * @throws {Error} `VIDEO_DECODER_UNAVAILABLE` — no usable decoder for `decodePolicy`.
 * @throws {Error} `VIDEO_SW_DECODER_DISABLED` — bundled SW requested but `ffmpeg-vsw` is missing.
 */
export async function createOfflineVideoBufferFromFile(
  source: FileSource,
  options?: CreateOfflineVideoBufferFromFileOptions
): Promise<OfflineVideoBufferRef> {
  assertFileSource(source);
  const raw = await getNative().createOfflineVideoBufferFromFile(
    source as Object,
    options?.decodePolicy ? { decodePolicy: options.decodePolicy } : {}
  );
  const info = mapInfo(raw) as OfflineVideoBufferInfo;
  if (__DEV__) {
    console.log(
      '[SherpaOnnx:video] createOfflineFromFile',
      info.bufferId,
      'kind=',
      source.kind
    );
  }
  return {
    info,
    bufferId: info.bufferId as OfflineVideoBufferHandle,
  };
}

/**
 * Create a recording live video ring (optional spool). With
 * `retention: { mode: 'maxDuration', maxMs }` the spool keeps the newest
 * `maxMs` and deletes older data while recording (event `spoolOverflow`).
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — native rejected the ring or retention options (`maxMs` not > 0, no `directory`).
 * @throws {Error} `VIDEO_INTERNAL_ERROR` — native create failed.
 */
export async function createEmptyLiveVideoBuffer(
  options?: CreateEmptyLiveVideoBufferOptions
): Promise<LiveVideoBufferRef> {
  let retentionMode = 0;
  let retentionMs: number | undefined;
  let path: string | undefined;
  const ret = options?.retention;
  if (ret === 'none') {
    retentionMode = 1;
  } else if (ret && typeof ret === 'object' && ret.mode === 'maxDuration') {
    retentionMode = 2;
    retentionMs = ret.maxMs;
  } else if (ret && typeof ret === 'object' && ret.mode === 'path') {
    retentionMode = 3;
    path = ret.directory;
  }
  const raw = await getNative().createEmptyLiveVideoBuffer({
    ringMs: options?.ringMs ?? 10_000,
    retentionMode,
    retentionMs,
    retentionPath: path,
    decodePolicy: options?.decodePolicy,
  });
  const info = mapInfo(raw) as LiveVideoBufferInfo;
  return {
    info,
    bufferId: info.bufferId as LiveVideoBufferHandleRecording,
    unsubscribeEvents: () => {},
  };
}

/**
 * Demux a file into an existing live video buffer. Runs on a native worker
 * (other calls answer meanwhile) and resolves when the file is in, or when
 * `finalizeLiveVideoBuffer` stopped it (the packets in so far stay).
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — bad `FileSource` or live id.
 * @throws {Error} `VIDEO_BUFFER_NOT_FOUND` — live buffer was released (also during the ingest).
 * @throws {Error} `VIDEO_BUFFER_INVALID_STATE` — the buffer is finished, or another ingest into it still runs.
 * @throws {Error} `VIDEO_FILE_CORRUPT` — ingest demux failed.
 * @throws {Error} `VIDEO_INTERNAL_ERROR` — native ingest failed.
 */
export async function ingestFileToLiveVideoBuffer(
  source: FileSource,
  live: LiveVideoBufferIdSource,
  options?: IngestFileToLiveOptions
): Promise<LiveVideoBufferInfo> {
  assertFileSource(source);
  const id = resolveLiveVideoBufferId(live);
  const raw = await getNative().ingestFileToLiveVideoBuffer(
    id,
    source as Object,
    {
      pacing: options?.pacing ?? 'asFast',
      includeAudio: options?.includeAudio ?? true,
    }
  );
  const info = mapInfo(raw) as LiveVideoBufferInfo;
  if (__DEV__) {
    console.log(
      '[SherpaOnnx:video] ingestFileToLive',
      id,
      'kind=',
      source.kind
    );
  }
  return info;
}

/**
 * Stop ingest and freeze a live video buffer as finished.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — malformed live id.
 * @throws {Error} `VIDEO_BUFFER_NOT_FOUND` — live buffer was released.
 * @throws {Error} `VIDEO_INTERNAL_ERROR` — native finalize failed.
 */
export async function finalizeLiveVideoBuffer(
  live: LiveVideoBufferIdSource
): Promise<LiveVideoBufferFinishedRef> {
  const id = resolveLiveVideoBufferId(live);
  const raw = await getNative().finalizeLiveVideoBuffer(id);
  const info = mapInfo(raw) as LiveVideoBufferInfo;
  return {
    bufferId: info.bufferId as LiveVideoBufferHandleFinished,
    info,
  };
}

/**
 * Read current video-buffer info.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — malformed buffer id.
 * @throws {Error} `VIDEO_BUFFER_NOT_FOUND` — buffer was released.
 */
export async function getPipelineVideoBufferInfo(
  source: PipelineVideoBufferIdSource
): Promise<PipelineVideoBufferInfo> {
  const id = resolvePipelineVideoBufferId(source);
  return mapInfo(await getNative().getVideoBufferInfo(id));
}

/**
 * List keyframe timestamps in `[fromUs, toUs]`.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — malformed buffer id.
 * @throws {Error} `VIDEO_BUFFER_NOT_FOUND` — buffer was released.
 */
export async function getVideoKeyframeTimes(
  source: PipelineVideoBufferIdSource,
  range: { fromUs: number; toUs: number },
  maxCount = 64
): Promise<number[]> {
  const id = resolvePipelineVideoBufferId(source);
  return getNative().getVideoKeyframeTimes(
    id,
    range.fromUs,
    range.toUs,
    maxCount
  );
}

/**
 * Release a video buffer and its native resources.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — malformed buffer id.
 */
export async function releasePipelineVideoBuffer(
  source: PipelineVideoBufferIdSource
): Promise<void> {
  const id = resolvePipelineVideoBufferId(source);
  await getNative().releasePipelineVideoBuffer(id);
}

/**
 * Sample decoded frames into an offline ImageBuffer.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — malformed video id.
 * @throws {Error} `VIDEO_BUFFER_INVALID_STATE` — still-recording live buffer.
 * @throws {Error} `VIDEO_DECODER_BUSY` — decode slot full.
 * @throws {Error} `VIDEO_DECODER_UNAVAILABLE` — no usable decoder for the policy.
 * @throws {Error} `VIDEO_MEMORY_BUDGET_EXCEEDED` — decoded/RGB copy exceeded the process cap.
 * @throws {Error} `VIDEO_SW_DECODER_DISABLED` — bundled SW requested but missing.
 * @throws {Error} `VIDEO_CANCELLED` — `signal` aborted.
 */
export async function createOfflineImageBufferFromVideo(
  video: OfflineVideoBufferIdSource,
  options?: CreateOfflineImageBufferFromVideoOptions
): Promise<OfflineImageBufferRef> {
  const id = resolveOfflineVideoBufferId(video);
  const sampling =
    options?.sampling === 'fps'
      ? 1
      : options?.sampling === 'keyframes'
      ? 3
      : options?.sampling === 'uniform'
      ? 4
      : options?.sampling === 'times' ||
        (options?.timesUs && options.timesUs.length > 0)
      ? 5
      : 0;
  if (__DEV__) {
    console.log(
      '[SherpaOnnx:video] createOfflineImageBufferFromVideo',
      id,
      options?.sampling ?? 'all',
      options?.fps ?? 0,
      options?.maxSide ?? 0
    );
  }
  const operationId = `vid_img_${Date.now()}_${++imageFromVideoOpId}`;
  let progressSubscription: { remove: () => void } | null = null;
  let abortHandler: (() => void) | null = null;
  try {
    if (options?.onProgress) {
      const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
      const onProgress = options.onProgress;
      progressSubscription = emitter.addListener(
        'decodeProgress',
        (raw: unknown) => {
          const event = raw as {
            operationId?: string;
            percent?: number;
            completed?: number;
            total?: number;
            ptsUs?: number;
          };
          if (event.operationId === operationId) {
            onProgress({
              percent: event.percent ?? 0,
              completed: event.completed ?? 0,
              total: event.total ?? 0,
              ptsUs: event.ptsUs ?? 0,
            });
          }
        }
      );
    }
    if (options?.signal) {
      if (options.signal.aborted) {
        throw sdkError('VIDEO_CANCELLED', 'Operation cancelled');
      }
      abortHandler = () => {
        getNative().cancelDecode(operationId);
      };
      options.signal.addEventListener('abort', abortHandler);
    }
    const raw = await getNative().createOfflineImageBufferFromVideo(id, {
      sampling,
      uniformCount: options?.uniformCount ?? 0,
      fps: options?.fps ?? 0,
      maxSide: options?.maxSide ?? 0,
      timesUs: options?.timesUs,
      decodePolicy: options?.decodePolicy,
      operationId,
    });
    if (raw.errorCode) {
      if (__DEV__) {
        console.log(
          '[SherpaOnnx:video] createOfflineImageBufferFromVideo fail',
          raw.errorCode,
          raw.errorMessage
        );
      }
      throw sdkError(raw.errorCode, raw.errorMessage ?? '');
    }
    const info = await getOfflineImageBufferInfo(
      (raw.imageBufferId ?? '') as never
    );
    return {
      info,
      bufferId: info.bufferId as OfflineImageBufferRef['bufferId'],
    };
  } finally {
    progressSubscription?.remove();
    if (abortHandler && options?.signal) {
      options.signal.removeEventListener('abort', abortHandler);
    }
  }
}

/**
 * Subscribe to live-ring ingest events. Unsubscribe with the returned function.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — malformed live id.
 */
export function subscribeLiveVideoBufferEvents(
  live: LiveVideoBufferIdSource,
  onEvent: (event: LiveVideoBufferEvent) => void
): () => void {
  const id = resolveLiveVideoBufferId(live);
  const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
  type LiveEventRaw = {
    type?: string;
    liveBufferId?: string;
    frameCount?: number;
    totalFramesWritten?: number;
    liveEdgeUs?: number;
    sampleIndex?: number;
    mediaTimeUs?: number;
    skippedUs?: number;
    payload?: unknown;
  };
  const sub = emitter.addListener('SherpaOnnxVideoEvent', (raw: unknown) => {
    let evt: LiveEventRaw | null = null;
    if (typeof raw === 'string') {
      try {
        evt = JSON.parse(raw) as LiveEventRaw;
      } catch {
        return;
      }
    } else if (raw && typeof raw === 'object') {
      evt = raw as LiveEventRaw;
    }
    if (!evt || evt.liveBufferId !== id) return;
    // Both platforms send the native event fields as a JSON string `payload`.
    if (typeof evt.payload === 'string' && evt.payload.length > 0) {
      try {
        const fields = JSON.parse(evt.payload) as LiveEventRaw;
        if (fields && typeof fields === 'object') {
          evt = { ...fields, ...evt };
        }
      } catch {
        // not JSON: keep the top-level fields
      }
    }
    const event: LiveVideoBufferEvent = {
      type: (evt.type as LiveVideoBufferEvent['type']) ?? 'packetsAppended',
      liveBufferId: id,
      frameCount: evt.frameCount,
      totalFramesWritten: evt.totalFramesWritten,
      liveEdgeUs: evt.liveEdgeUs,
    };
    if (event.type === 'audioTapGap') {
      event.sampleIndex = evt.sampleIndex;
      event.mediaTimeUs = evt.mediaTimeUs;
      event.skippedUs = evt.skippedUs;
    }
    onEvent(event);
  });
  return () => sub.remove();
}

/**
 * Extract clip audio into an offline AudioBuffer.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — bad id, `targetSampleRateHz`, `fromUs` or `toUs`.
 * @throws {Error} `VIDEO_CANCELLED` — `signal` aborted.
 * @throws {Error} `VIDEO_NO_AUDIO_TRACK` — clip has no audio.
 * @throws {Error} `VIDEO_AUDIO_CODEC_UNSUPPORTED` — audio codec not in the SDK FFmpeg build.
 * @throws {Error} `VIDEO_AUDIO_DECODE_FAILED` — extract produced no PCM or decode failed.
 */
export async function createOfflineAudioBufferFromVideo(
  video: OfflineVideoBufferIdSource,
  options?: CreateOfflineAudioBufferFromVideoOptions
): Promise<VideoAudioExtractResult> {
  const id = resolveOfflineVideoBufferId(video);
  const targetSampleRateHz =
    options?.targetSampleRateHz === undefined
      ? 16000
      : options.targetSampleRateHz;
  if (
    typeof targetSampleRateHz !== 'number' ||
    !Number.isFinite(targetSampleRateHz) ||
    targetSampleRateHz < 0
  ) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'targetSampleRateHz must be a finite number >= 0'
    );
  }
  const fromUs = options?.fromUs ?? 0;
  if (typeof fromUs !== 'number' || !Number.isFinite(fromUs) || fromUs < 0) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'fromUs must be a finite number >= 0'
    );
  }
  const toUs = options?.toUs;
  if (toUs !== undefined) {
    if (typeof toUs !== 'number' || !Number.isFinite(toUs)) {
      throw sdkError('VIDEO_INVALID_ARGUMENT', 'toUs must be a finite number');
    }
    if (toUs <= fromUs) {
      throw sdkError('VIDEO_INVALID_ARGUMENT', 'toUs must be > fromUs');
    }
  }
  const startUs = Math.round(fromUs);
  const endUs = toUs === undefined ? -1 : Math.round(toUs);
  const operationId = `vid_aud_${Date.now()}_${++extractOpId}`;
  let progressSubscription: { remove: () => void } | null = null;
  let abortHandler: (() => void) | null = null;
  try {
    if (options?.onProgress) {
      const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
      const onProgress = options.onProgress;
      progressSubscription = emitter.addListener(
        'decodeProgress',
        (raw: unknown) => {
          const event = raw as {
            operationId?: string;
            percent?: number;
            decodedUs?: number;
          };
          if (event.operationId === operationId) {
            if (__DEV__) {
              console.log(
                '[SherpaOnnx:video] extract audio progress',
                'op=',
                operationId,
                'percent=',
                event.percent ?? 0,
                'decodedUs=',
                event.decodedUs ?? 0
              );
            }
            onProgress({
              percent: event.percent ?? 0,
              decodedUs: event.decodedUs ?? 0,
            });
          }
        }
      );
    }
    if (options?.signal) {
      if (options.signal.aborted) {
        throw sdkError('VIDEO_CANCELLED', 'Operation cancelled');
      }
      abortHandler = () => {
        getNative().cancelDecode(operationId);
      };
      options.signal.addEventListener('abort', abortHandler);
    }
    const raw = await getNative().createOfflineAudioBufferFromVideo(id, {
      startUs,
      endUs,
      targetSampleRateHz,
      operationId,
    });
    if (raw.errorCode) {
      throw sdkError(raw.errorCode, raw.errorMessage ?? '');
    }
    const info = {
      bufferId: raw.bufferId ?? '',
      kind: 'offlinePcmBuffer' as const,
      state: 'immutable' as const,
      sampleRate: raw.sampleRate ?? 0,
      channelCount: raw.channelCount ?? 1,
      numSamples: raw.numSamples ?? 0,
      durationUs: raw.durationUs ?? 0,
      storageKind: raw.storageKind as 'ram' | 'mmap' | undefined,
    };
    const audio: OfflineAudioBufferRef = {
      info,
      bufferId: info.bufferId as OfflineAudioBufferRef['bufferId'],
    };
    return {
      audio,
      mediaStartUs: raw.mediaStartUs ?? 0,
      sourceCodec: raw.sourceCodec ?? '',
      sourceSampleRate: raw.sourceSampleRate ?? 0,
      sourceChannels: raw.sourceChannels ?? 0,
    };
  } finally {
    progressSubscription?.remove();
    if (abortHandler && options?.signal) {
      options.signal.removeEventListener('abort', abortHandler);
    }
  }
}

/**
 * Tap live-video audio into a recording AudioBuffer. `stop()` ends the tap and finalizes audio.
 * The tap starts at the oldest audio the live buffer still holds: `mediaStartUs` is the
 * media time of PCM sample 0. Audio the buffer drops before the tap reads it is skipped
 * (not filled with silence); each skip emits an `audioTapGap` event on
 * {@link subscribeLiveVideoBufferEvents}.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — malformed live id, a bad `targetSampleRateHz` / `ringMs`, or a `startAt` option (not supported).
 * @throws {Error} `VIDEO_NO_AUDIO_TRACK` — the live buffer has no (decodable) audio track.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — live audio create rejected rate/channels.
 * @throws {Error} `VIDEO_INTERNAL_ERROR` — native tap failed.
 */
export async function createLiveAudioBufferFromLiveVideo(
  live: LiveVideoBufferIdSource,
  options?: CreateLiveAudioBufferFromLiveVideoOptions
): Promise<{
  audio: LiveAudioBufferRef;
  mediaStartUs: number;
  stop(): Promise<void>;
}> {
  const id = resolveLiveVideoBufferId(live);
  if ((options as { startAt?: unknown } | undefined)?.startAt !== undefined) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'startAt is not supported; the tap starts at the oldest audio the live buffer holds'
    );
  }
  const requested = options?.targetSampleRateHz ?? 16000;
  if (
    typeof requested !== 'number' ||
    !Number.isFinite(requested) ||
    requested < 0
  ) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'targetSampleRateHz must be a finite number >= 0'
    );
  }
  const ringMs = options?.ringMs;
  if (
    ringMs !== undefined &&
    (typeof ringMs !== 'number' || !Number.isFinite(ringMs) || ringMs <= 0)
  ) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'ringMs must be a finite number > 0'
    );
  }
  let target = Math.round(requested);
  if (target === 0) {
    // Keep the clip's rate: the live AudioBuffer needs it before the tap starts.
    const info = mapInfo(await getNative().getVideoBufferInfo(id));
    const sourceRate = info.audio?.decodable ? info.audio.sampleRate : 0;
    if (!sourceRate) {
      throw sdkError(
        'VIDEO_NO_AUDIO_TRACK',
        'the live buffer has no decodable audio track'
      );
    }
    target = sourceRate;
  }
  const audio = await createEmptyLiveAudioBuffer({
    sampleRate: target,
    channelCount: 1,
    ringMs,
  });
  let started: { mediaStartUs?: number } | null | undefined;
  try {
    started = await getNative().startLiveVideoAudioTap(
      id,
      audio.bufferId,
      target
    );
  } catch (e) {
    // The tap never ran: do not leave its live AudioBuffer behind.
    await releasePipelineAudioBuffer(audio).catch(() => undefined);
    throw e;
  }
  return {
    audio,
    mediaStartUs: started?.mediaStartUs ?? 0,
    stop: async () => {
      await getNative().stopLiveVideoAudioTap(id);
      await finalizeLiveAudioBuffer(audio.bufferId);
    },
  };
}

function toExportPhase(phase: string | undefined): ExportVideoPhase {
  return phase === 'audio' ||
    phase === 'finishing' ||
    phase === 'paused' ||
    phase === 'resumed'
    ? phase
    : 'video';
}

function parseExportReport(raw: unknown): ExportVideoReport | undefined {
  if (typeof raw !== 'string' || raw.length === 0) {
    return undefined;
  }
  try {
    return JSON.parse(raw) as ExportVideoReport;
  } catch {
    return undefined;
  }
}

function isFiniteNumber(v: unknown): v is number {
  return typeof v === 'number' && Number.isFinite(v);
}

/**
 * Validates `segments`; returns them with integer µs, or `undefined` when absent.
 * @internal shared with the preview (`videopreview`), which takes the same description.
 */
export function normalizeExportSegments(
  segments: ExportVideoSegment[] | undefined
): ExportVideoSegment[] | undefined {
  if (segments === undefined) {
    return undefined;
  }
  if (!Array.isArray(segments) || segments.length === 0) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'segments must be a non-empty array'
    );
  }
  return segments.map((seg, i): ExportVideoSegment => {
    if (seg === null || typeof seg !== 'object') {
      throw sdkError(
        'VIDEO_INVALID_ARGUMENT',
        `segments[${i}] must be an object`
      );
    }
    if (seg.durationUs !== undefined) {
      // E16: a still image for `durationUs`.
      if (
        seg.fromUs !== undefined ||
        seg.toUs !== undefined ||
        seg.blankUs !== undefined
      ) {
        throw sdkError(
          'VIDEO_INVALID_ARGUMENT',
          `segments[${i}] is either { durationUs, source: { image } }, { blankUs } or { fromUs, toUs }`
        );
      }
      const durationUs = isFiniteNumber(seg.durationUs)
        ? Math.trunc(seg.durationUs)
        : 0;
      if (durationUs <= 0) {
        throw sdkError(
          'VIDEO_INVALID_ARGUMENT',
          `segments[${i}].durationUs must be a finite number >= 1`
        );
      }
      const source = normalizeCompositionSource(
        seg.source,
        `segments[${i}].source`,
        'image'
      ) as { image: FileSource };
      const still: ExportVideoSegment = { durationUs, source };
      const fit = normalizeFit(seg.fit, `segments[${i}].fit`);
      if (fit !== undefined) still.fit = fit;
      const crop = normalizeCrop(seg.crop, `segments[${i}].crop`);
      if (crop !== undefined) still.crop = crop;
      return still;
    }
    if (seg.blankUs !== undefined) {
      if (seg.fromUs !== undefined || seg.toUs !== undefined) {
        throw sdkError(
          'VIDEO_INVALID_ARGUMENT',
          `segments[${i}] is either { blankUs } or { fromUs, toUs }`
        );
      }
      if (seg.fit !== undefined || seg.crop !== undefined) {
        throw sdkError(
          'VIDEO_INVALID_ARGUMENT',
          `segments[${i}] is a blank: it takes no fit or crop`
        );
      }
      const blankUs = isFiniteNumber(seg.blankUs) ? Math.trunc(seg.blankUs) : 0;
      if (blankUs <= 0) {
        throw sdkError(
          'VIDEO_INVALID_ARGUMENT',
          `segments[${i}].blankUs must be a finite number >= 1`
        );
      }
      return { blankUs };
    }
    if (
      !isFiniteNumber(seg.fromUs) ||
      !isFiniteNumber(seg.toUs) ||
      seg.fromUs < 0 ||
      seg.toUs <= seg.fromUs
    ) {
      throw sdkError(
        'VIDEO_INVALID_ARGUMENT',
        `segments[${i}] needs finite 0 <= fromUs < toUs`
      );
    }
    const clip: ExportVideoClipSegment = {
      fromUs: Math.trunc(seg.fromUs),
      toUs: Math.trunc(seg.toUs),
    };
    if (seg.source !== undefined) {
      // E15: a range of another video.
      clip.source = normalizeCompositionSource(
        seg.source,
        `segments[${i}].source`,
        'video'
      ) as ExportVideoClipSegment['source'];
    }
    const fit = normalizeFit(seg.fit, `segments[${i}].fit`);
    if (fit !== undefined) clip.fit = fit;
    const crop = normalizeCrop(seg.crop, `segments[${i}].crop`);
    if (crop !== undefined) clip.crop = crop;
    // E25: checked by `prepareColor`.
    if (seg.colorOverride !== undefined) clip.colorOverride = seg.colorOverride;
    if (seg.lut !== undefined) clip.lut = seg.lut;
    return clip;
  });
}

/**
 * Native wire format: `[fromUs, toUs, blankUs]` per segment (`blankUs` 0 = clip
 * range; a still is timed like a blank, its image comes with the composition's
 * `pieces`).
 * @internal shared with the preview (`videopreview`).
 */
export function flattenExportSegments(
  segments: ExportVideoSegment[]
): number[] {
  return segments.flatMap((seg) =>
    seg.blankUs !== undefined
      ? [0, 0, seg.blankUs]
      : seg.durationUs !== undefined
      ? [0, 0, seg.durationUs]
      : [seg.fromUs, seg.toUs, 0]
  );
}

/**
 * E24: opens the composition's video files as VideoBuffers for the call and
 * builds its native wire object (`undefined`: the clip alone).
 * @internal shared with the preview (`videopreview`).
 */
export function prepareExportComposition(
  mainId: string,
  segments: ExportVideoSegment[] | undefined,
  layers: ExportVideoOptions['layers'],
  color?: PreparedColor
): Promise<PreparedComposition> {
  return prepareComposition(
    mainId,
    segments,
    layers,
    {
      openVideo: async (source) =>
        (await createOfflineVideoBufferFromFile(source)).bufferId,
      bufferId: (source) =>
        resolveOfflineVideoBufferId(source as OfflineVideoBufferIdSource),
      release: (id) => releasePipelineVideoBuffer(id),
    },
    color
  );
}

function resolveExportAudio(audio: ExportVideoAudio | undefined): {
  source: 'track' | 'none' | 'buffer' | 'mix';
  bufferId?: string;
  mix?: MixPlan | AudioMixer;
} {
  if (audio === undefined) {
    return { source: 'track' };
  }
  if (
    'mix' in audio &&
    (audio.source === undefined || audio.source === 'mix')
  ) {
    if (audio.mix == null || typeof audio.mix !== 'object') {
      throw sdkError(
        'VIDEO_INVALID_ARGUMENT',
        'audio.mix must be a MixPlan or an AudioMixer'
      );
    }
    return { source: 'mix', mix: audio.mix };
  }
  switch (audio?.source) {
    case 'track':
    case 'none':
      return { source: audio.source };
    case 'buffer': {
      const id = resolvePipelineAudioBufferId(audio.buffer);
      if (!id.startsWith('off_')) {
        throw sdkError(
          'VIDEO_INVALID_ARGUMENT',
          'audio.buffer must be an offline AudioBuffer (finalize and transfer a live buffer first)'
        );
      }
      return { source: 'buffer', bufferId: id };
    }
    default:
      throw sdkError(
        'VIDEO_INVALID_ARGUMENT',
        "audio.source must be 'track', 'none', 'buffer' or 'mix'"
      );
  }
}

const TEXT_CODECS_BY_CONTAINER: Record<
  VideoExportContainer,
  readonly ExportVideoTextCodec[]
> = {
  mp4: ['mov_text'],
  mov: ['mov_text'],
  mkv: ['subrip', 'ass', 'webvtt'],
  webm: ['webvtt'],
};

type NativeTextTrack = {
  codec: ExportVideoTextCodec;
  language: string;
  title: string;
  isDefault: boolean;
  /** `[from0, to0, from1, to1, …]` in µs. */
  times: number[];
  texts: string[];
};

function normalizeExportTextTracks(
  tracks: ExportVideoTextTrack[] | undefined,
  format: VideoExportContainer
): NativeTextTrack[] | undefined {
  if (tracks === undefined) {
    return undefined;
  }
  if (!Array.isArray(tracks)) {
    throw sdkError('VIDEO_INVALID_ARGUMENT', 'textTracks must be an array');
  }
  const allowed = TEXT_CODECS_BY_CONTAINER[format];
  let defaults = 0;
  const out = tracks.map((t, i) => {
    const at = `textTracks[${i}]`;
    const codec = t?.codec ?? allowed[0]!;
    if (!allowed.includes(codec)) {
      throw sdkError(
        'VIDEO_INVALID_ARGUMENT',
        `${at}.codec ${String(
          codec
        )} cannot go into ${format} (use ${allowed.join(', ')})`
      );
    }
    if (t.language !== undefined && !/^[a-z]{3}$/.test(t.language)) {
      throw sdkError(
        'VIDEO_INVALID_ARGUMENT',
        `${at}.language must be an ISO 639-2 code (three lower-case letters)`
      );
    }
    if (!Array.isArray(t.cues) || t.cues.length === 0) {
      throw sdkError(
        'VIDEO_INVALID_ARGUMENT',
        `${at}.cues must be a non-empty array`
      );
    }
    const times: number[] = [];
    const texts: string[] = [];
    t.cues.forEach((c, k) => {
      if (
        !isFiniteNumber(c?.fromUs) ||
        !isFiniteNumber(c?.toUs) ||
        c.fromUs < 0 ||
        c.toUs <= c.fromUs ||
        typeof c.text !== 'string'
      ) {
        throw sdkError(
          'VIDEO_INVALID_ARGUMENT',
          `${at}.cues[${k}] needs finite 0 <= fromUs < toUs and a text`
        );
      }
      times.push(Math.trunc(c.fromUs), Math.trunc(c.toUs));
      texts.push(c.text);
    });
    if (t.default) defaults += 1;
    return {
      codec,
      language: t.language ?? '',
      title: t.title ?? '',
      isDefault: t.default === true,
      times,
      texts,
    };
  });
  if (defaults > 1) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'at most one text track can be the default'
    );
  }
  return out;
}

function isFraction(v: unknown): v is number {
  return isFiniteNumber(v) && v >= 0 && v <= 1;
}

/** @internal shared with the preview (`videopreview`). */
export function normalizeExportOverlays(
  overlays: ExportVideoOverlay[] | undefined
): ExportVideoOverlay[] | undefined {
  if (overlays === undefined) {
    return undefined;
  }
  if (!Array.isArray(overlays)) {
    throw sdkError('VIDEO_INVALID_ARGUMENT', 'overlays must be an array');
  }
  return overlays.map((o, i) => {
    const at = `overlays[${i}]`;
    if (o?.image == null || typeof o.image !== 'object') {
      throw sdkError(
        'VIDEO_INVALID_ARGUMENT',
        `${at}.image must be a FileSource`
      );
    }
    assertFileSourceSupportedOnPlatform(o.image);
    if (
      !isFiniteNumber(o.fromUs) ||
      !isFiniteNumber(o.toUs) ||
      o.fromUs < 0 ||
      o.toUs <= o.fromUs
    ) {
      throw sdkError(
        'VIDEO_INVALID_ARGUMENT',
        `${at} needs finite 0 <= fromUs < toUs`
      );
    }
    if (
      !isFraction(o.x) ||
      !isFraction(o.y) ||
      !isFraction(o.w) ||
      !isFraction(o.h) ||
      o.w === 0 ||
      o.h === 0
    ) {
      throw sdkError(
        'VIDEO_INVALID_ARGUMENT',
        `${at} x, y, w, h must be fractions of the frame (0..1, w and h > 0)`
      );
    }
    const opacity = o.opacity ?? 1;
    if (!isFraction(opacity)) {
      throw sdkError('VIDEO_INVALID_ARGUMENT', `${at}.opacity must be 0..1`);
    }
    return {
      image: o.image,
      fromUs: Math.trunc(o.fromUs),
      toUs: Math.trunc(o.toUs),
      x: o.x,
      y: o.y,
      w: o.w,
      h: o.h,
      opacity,
    };
  });
}

/**
 * Transcode a clip to `output` (`mp4`/`mov`/`mkv`/`webm`).
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — bad id, format, codec, bitrate, range, or `maxSide`.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — destination kind is not valid on this OS.
 * @throws {Error} `VIDEO_CANCELLED` — `signal` aborted.
 * @throws {Error} `VIDEO_DECODER_BUSY` — decode slot full.
 * @throws {Error} `VIDEO_ENCODER_BUSY` — encode slot full.
 * @throws {Error} `VIDEO_DECODER_UNAVAILABLE` — no usable decoder for `decodePolicy`.
 * @throws {Error} `VIDEO_ENCODER_UNAVAILABLE` — no usable encoder for `codec` / `encodePolicy`.
 * @throws {Error} `VIDEO_MEMORY_BUDGET_EXCEEDED` — decoded-frame cap exceeded.
 * @throws {Error} `VIDEO_ENCODE_FAILED` — encode or mux failed.
 * @throws {Error} `AUDIO_MIX_INVALID_PLAN` / `AUDIO_MIX_SOURCE_FAILED` — `audio.mix` plan rejected (see `createAudioMixer`).
 * @throws {Error} `AUDIO_MIX_NOT_FOUND` — `audio.mix` is a mixer that was released.
 * @throws {Error} `VIDEO_BUFFER_INVALID_STATE` — the clip or a composition source is a recording live buffer.
 * @throws {Error} `VIDEO_COMPOSE_TEXT_FAILED` — the platform text engine is missing or failed on one of the `texts`.
 * @throws {Error} `VIDEO_COMPOSE_INTERNAL_ERROR` — a compositor pipeline invariant failed (an SDK bug).
 */
export async function exportVideo(
  video: OfflineVideoBufferIdSource,
  output: FileDestination,
  format: VideoExportContainer,
  options?: ExportVideoOptions
): Promise<ExportVideoResult> {
  const id = resolveOfflineVideoBufferId(video);
  if (!(VIDEO_EXPORT_FORMATS as readonly string[]).includes(format)) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      `format must be one of ${VIDEO_EXPORT_FORMATS.join(', ')}`
    );
  }
  const codec: VideoExportCodec = options?.codec ?? 'h264';
  if (!(VIDEO_EXPORT_CODECS as readonly string[]).includes(codec)) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      `codec must be one of ${VIDEO_EXPORT_CODECS.join(', ')}`
    );
  }
  if (codec === 'vp9' && format !== 'webm' && format !== 'mkv') {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'codec vp9 requires format webm or mkv'
    );
  }
  const bitrate = options?.bitrate ?? 2_000_000;
  if (!Number.isFinite(bitrate) || bitrate <= 0) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'bitrate must be a finite number > 0'
    );
  }
  const fromUs = options?.fromUs;
  const toUs = options?.toUs;
  assertTimeRange(fromUs, toUs);
  const maxSide = assertMaxSide(options?.maxSide);
  const segments = normalizeExportSegments(options?.segments);
  if (segments && (fromUs !== undefined || toUs !== undefined)) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'use either segments or fromUs/toUs, not both'
    );
  }
  const audio = resolveExportAudio(options?.audio);
  const overlays = normalizeExportOverlays(options?.overlays);
  const layers = normalizeExportLayers(options?.layers);
  const framing = buildFraming(options, segments);
  const texts = normalizeVideoTexts(options?.texts);
  const textTracks = normalizeExportTextTracks(options?.textTracks, format);
  const color = prepareColor(options, segments, layers);
  if (options?.dynamicRange === 'keepHdr' && codec !== 'hevc') {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      "dynamicRange 'keepHdr' needs codec 'hevc'"
    );
  }
  assertFileDestinationSupportedOnPlatform(output);

  const operationId = `vid_exp_${Date.now()}_${++exportOpId}`;
  let progressSubscription: { remove: () => void } | null = null;
  let abortHandler: (() => void) | null = null;
  // A plan gets a mixer for this export only; a mixer passed in is the caller's.
  let ownMixer: AudioMixer | null = null;
  let audioMixerId: string | undefined;
  let composition: PreparedComposition | null = null;
  try {
    composition = await prepareExportComposition(id, segments, layers, color);
    if (audio.mix) {
      if ('mixerId' in audio.mix && typeof audio.mix.mixerId === 'string') {
        audioMixerId = audio.mix.mixerId;
      } else {
        ownMixer = await createAudioMixer(audio.mix as MixPlan);
        audioMixerId = ownMixer.mixerId;
      }
    }
    if (options?.onProgress) {
      const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
      const onProgress = options.onProgress;
      progressSubscription = emitter.addListener(
        'decodeProgress',
        (raw: unknown) => {
          const event = raw as {
            operationId?: string;
            percent?: number;
            encodedUs?: number;
            phase?: string;
          };
          if (event.operationId === operationId) {
            onProgress({
              percent: event.percent ?? 0,
              encodedUs: event.encodedUs ?? 0,
              phase: toExportPhase(event.phase),
            });
          }
        }
      );
    }
    if (options?.signal) {
      if (options.signal.aborted) {
        throw sdkError('VIDEO_CANCELLED', 'Operation cancelled');
      }
      abortHandler = () => {
        getNative().cancelDecode(operationId);
      };
      options.signal.addEventListener('abort', abortHandler);
    }
    const result = await getNative().exportVideo(
      id,
      output as unknown as Object,
      format,
      {
        codec,
        bitrate: Math.trunc(bitrate),
        fromUs: fromUs !== undefined ? Math.trunc(fromUs) : undefined,
        toUs: toUs !== undefined ? Math.trunc(toUs) : undefined,
        maxSide: Math.trunc(maxSide),
        operationId,
        decodePolicy: options?.decodePolicy,
        encodePolicy: options?.encodePolicy,
        audioSource: audio.source,
        audioBufferId: audio.bufferId,
        audioMixerId,
        segments: segments ? flattenExportSegments(segments) : undefined,
        framing,
        canvasColor: canvasColorOf(options?.canvas),
        overlays,
        texts,
        textTracks,
        composition: composition.wire,
        background: options?.background,
      }
    );
    if (__DEV__) {
      console.log('[SherpaOnnx:video] exportVideo', id, format, codec, result);
    }
    const report = parseExportReport(
      (result as { report?: string } | null)?.report
    );
    const file = parseResolvedFileRef(result);
    return report ? { ...file, report } : file;
  } finally {
    progressSubscription?.remove();
    if (abortHandler && options?.signal) {
      options.signal.removeEventListener('abort', abortHandler);
    }
    if (ownMixer) {
      await ownMixer.destroy().catch(() => undefined);
    }
    await composition?.release();
  }
}

/**
 * Decode the nearest frame at `ptsUs` and write it via fileio.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — malformed video id.
 * @throws {Error} `VIDEO_FRAME_OUT_OF_RANGE` — `ptsUs` outside the clip.
 * @throws {Error} `VIDEO_DECODER_BUSY` — decode slot full.
 * @throws {Error} `VIDEO_DECODER_UNAVAILABLE` — no usable decoder for the policy.
 * @throws {Error} `VIDEO_MEMORY_BUDGET_EXCEEDED` — decoded/RGB copy exceeded the process cap.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — destination kind is not valid on this OS.
 * @throws {Error} `IMAGE_ENCODE_FAILED` — still encode failed.
 */
export async function exportVideoFrame(
  video: OfflineVideoBufferIdSource,
  ptsUs: number,
  destination: FileDestination,
  options?: ExportVideoFrameOptions
): Promise<ResolvedFileRef> {
  if (!Number.isFinite(ptsUs) || ptsUs < 0) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'ptsUs must be a finite number >= 0'
    );
  }
  assertTimeRange(options?.fromUs, options?.toUs);
  const stillMaxSide = assertMaxSide(options?.maxSide);
  const segments = normalizeExportSegments(options?.segments);
  if (
    segments &&
    (options?.fromUs !== undefined || options?.toUs !== undefined)
  ) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'use either segments or fromUs/toUs, not both'
    );
  }
  const overlays = normalizeExportOverlays(options?.overlays);
  const texts = normalizeVideoTexts(options?.texts);
  const layers = normalizeExportLayers(options?.layers);
  const framing = buildFraming(options, segments);
  const videoId = resolveOfflineVideoBufferId(video);
  // The still is rendered by the GPU compositor: the frame an export of the
  // same composition shows at `ptsUs` (without one: the clip's frame nearest
  // to `ptsUs`, at `maxSide`).
  const composition = await prepareExportComposition(
    videoId,
    segments,
    layers,
    prepareColor(
      { colorOverride: options?.colorOverride, lut: options?.lut },
      segments,
      layers
    )
  );
  let rendered: { imageBufferId: string };
  try {
    rendered = await getNative().renderVideoFrame(videoId, Math.trunc(ptsUs), {
      maxSide: Math.trunc(stillMaxSide),
      decodePolicy: options?.decodePolicy,
      fromUs:
        options?.fromUs !== undefined ? Math.trunc(options.fromUs) : undefined,
      toUs: options?.toUs !== undefined ? Math.trunc(options.toUs) : undefined,
      segments: segments ? flattenExportSegments(segments) : undefined,
      framing,
      canvasColor: canvasColorOf(options?.canvas),
      overlays,
      texts,
      composition: composition.wire,
    });
  } finally {
    await composition.release();
  }
  const img = { imageBufferId: rendered.imageBufferId };
  try {
    return await exportOfflineImageBufferFrame(
      img.imageBufferId,
      0,
      destination,
      {
        format: options?.format ?? 'jpeg',
        quality: options?.quality,
        maxSide: options?.maxSide,
        encodePolicy: options?.encodePolicy,
      }
    );
  } finally {
    await releasePipelineImageBuffer(img.imageBufferId);
  }
}

/**
 * Timeline thumbnails: the frames at `timesUs`, rendered small by the GPU
 * compositor (the frames an export of the same composition shows at those
 * times, the rule of `exportVideoFrame`) into one offline image buffer. One
 * decode session for the batch; ask for the times in playback order.
 * @throws {Error} `VIDEO_INVALID_ARGUMENT` — malformed video id, no times, a non-finite time, or a bad `maxSide` / `fromUs` / `toUs`.
 * @throws {Error} `VIDEO_FRAME_OUT_OF_RANGE` — a time outside the clip / composition.
 * @throws {Error} `VIDEO_GPU_UNAVAILABLE` — no GPU compositor on this device.
 * @throws {Error} `VIDEO_DECODER_UNAVAILABLE` — no usable decoder for the policy.
 */
export async function renderVideoThumbnails(
  video: OfflineVideoBufferIdSource,
  timesUs: number[],
  options?: RenderVideoThumbnailsOptions
): Promise<RenderVideoThumbnailsResult> {
  if (
    !Array.isArray(timesUs) ||
    timesUs.length === 0 ||
    timesUs.some((t) => !Number.isFinite(t) || t < 0)
  ) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'timesUs must be a non-empty array of finite times >= 0'
    );
  }
  assertTimeRange(options?.fromUs, options?.toUs);
  const thumbMaxSide = assertMaxSide(options?.maxSide, 160);
  const segments = normalizeExportSegments(options?.segments);
  if (
    segments &&
    (options?.fromUs !== undefined || options?.toUs !== undefined)
  ) {
    throw sdkError(
      'VIDEO_INVALID_ARGUMENT',
      'use either segments or fromUs/toUs, not both'
    );
  }
  const layers = normalizeExportLayers(options?.layers);
  const framing = buildFraming(options, segments);
  const videoId = resolveOfflineVideoBufferId(video);
  const composition = await prepareExportComposition(
    videoId,
    segments,
    layers,
    prepareColor(
      { colorOverride: options?.colorOverride, lut: options?.lut },
      segments,
      layers
    )
  );
  let rawResult: unknown;
  try {
    rawResult = await getNative().renderVideoThumbnails(
      videoId,
      timesUs.map((t) => Math.trunc(t)),
      {
        maxSide: Math.trunc(thumbMaxSide),
        decodePolicy: options?.decodePolicy,
        fromUs:
          options?.fromUs !== undefined
            ? Math.trunc(options.fromUs)
            : undefined,
        toUs:
          options?.toUs !== undefined ? Math.trunc(options.toUs) : undefined,
        segments: segments ? flattenExportSegments(segments) : undefined,
        framing,
        canvasColor: canvasColorOf(options?.canvas),
        composition: composition.wire,
      }
    );
  } finally {
    await composition.release();
  }
  const raw = rawResult as {
    imageBufferId: string;
    width: number;
    height: number;
    renderer?: string;
    decodePath?: string;
    renderMs?: number;
    frames?: Array<{
      outPtsUs: number;
      sourceFrameIndex: number;
      sourcePtsUs: number;
    }>;
  };
  const info = await getOfflineImageBufferInfo(raw.imageBufferId as never);
  return {
    image: {
      info,
      bufferId: info.bufferId as OfflineImageBufferRef['bufferId'],
    },
    width: Number(raw.width),
    height: Number(raw.height),
    frames: (raw.frames ?? []).map((f, i) => ({
      timeUs: timesUs[i] ?? 0,
      outPtsUs: Number(f.outPtsUs),
      sourceFrameIndex: Number(f.sourceFrameIndex),
      sourcePtsUs: Number(f.sourcePtsUs),
    })),
    renderer: String(raw.renderer ?? ''),
    decodePath: String(raw.decodePath ?? ''),
    renderMs: Number(raw.renderMs ?? 0),
  };
}

export type {
  VideoText,
  VideoTextAlign,
  VideoTextBox,
  VideoTextHighlight,
  VideoTextShadow,
  VideoTextStroke,
  VideoTextStyle,
  VideoTextWord,
} from './texts';

export type {
  RenderVideoThumbnailsOptions,
  RenderVideoThumbnailsResult,
  VideoThumbnailFrame,
  CreateEmptyLiveVideoBufferOptions,
  CreateOfflineAudioBufferFromVideoOptions,
  CreateOfflineImageBufferFromVideoOptions,
  CreateOfflineVideoBufferFromFileOptions,
  ExportOutputSize,
  ExportVideoAudio,
  ExportVideoCanvas,
  ExportVideoCanvasBackground,
  ExportVideoCrop,
  ExportVideoFit,
  ExportVideoFrameOptions,
  ExportVideoOptions,
  ExportVideoOverlay,
  ExportVideoPhase,
  ExportVideoProgress,
  ExportVideoReport,
  ExportVideoResult,
  ExportVideoBlankSegment,
  ExportVideoClipSegment,
  ExportVideoImageSource,
  ExportVideoLayer,
  ExportVideoLayerBox,
  ExportVideoSourceRect,
  ExportVideoSegment,
  ExportVideoStillSegment,
  ExportVideoVideoSource,
  ExportVideoTextCodec,
  ExportVideoTextCue,
  ExportVideoTextTrack,
  IngestFileToLiveOptions,
  LiveVideoBufferEvent,
  LiveVideoBufferEventType,
  LiveVideoBufferFinishedRef,
  LiveVideoBufferHandle,
  LiveVideoBufferHandleFinished,
  LiveVideoBufferHandleRecording,
  LiveVideoBufferIdSource,
  LiveVideoBufferInfo,
  LiveVideoBufferRef,
  OfflineVideoBufferHandle,
  OfflineVideoBufferIdSource,
  OfflineVideoBufferInfo,
  OfflineVideoBufferRef,
  PipelineVideoBufferIdSource,
  PipelineVideoBufferInfo,
  PipelineVideoBufferKind,
  VideoAudioExtractResult,
  VideoAudioTrackInfo,
  VideoExportCodec,
  VideoExportContainer,
  VideoFileContainerProbe,
  VideoFileDurationProbe,
  VideoProbe,
  VideoProbeColor,
  VideoColorCurve,
  VideoColorOverride,
  VideoColorLook,
  VideoLut,
  VideoDynamicRange,
  HdrExportSupport,
  VideoRetention,
  CreateLiveAudioBufferFromLiveVideoOptions,
} from './types';
