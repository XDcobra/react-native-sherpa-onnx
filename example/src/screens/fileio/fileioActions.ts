import { Image, Platform } from 'react-native';
import {
  pick,
  pickDirectory,
  saveDocuments,
  types,
  isErrorWithCode,
  errorCodes,
} from '@react-native-documents/picker';
import {
  DocumentDirectoryPath,
  mkdir,
  unlink,
} from '@dr.pogodin/react-native-fs';
import {
  probeAudioFileContainer,
  probeAudioFileDuration,
  saveAudioAsFile,
  type AudioOutputFormat,
  type AudioSaveInput,
} from 'react-native-sherpa-onnx/audio';
import type {
  FileDestination,
  FileSource,
  ResolvedFileRef,
} from 'react-native-sherpa-onnx/fileio';
import {
  createEmptyLiveAudioBuffer,
  createOfflineAudioBufferFromFile,
  finalizeLiveAudioBuffer,
  ingestFileToLiveAudioBuffer,
  releasePipelineAudioBuffer,
} from 'react-native-sherpa-onnx/audiobuffer';
import type { CodecPolicy } from 'react-native-sherpa-onnx/codec';
import {
  createOfflineImageBufferFromFiles,
  ensureOfflineImageBufferFrame,
  exportOfflineImageBufferFrame,
  probeImageFileContainer,
  releasePipelineImageBuffer,
  type ImageExportFormat,
} from 'react-native-sherpa-onnx/imagebuffer';
import {
  createOfflineVideoBufferFromFile,
  exportVideo,
  exportVideoFrame,
  getExportOutputSize,
  getHdrExportSupport,
  probeVideo,
  probeVideoFileContainer,
  probeVideoFileDuration,
  releasePipelineVideoBuffer,
  type VideoExportContainer,
  type VideoExportCodec,
  type ExportVideoCanvas,
  type ExportVideoFit,
  type ExportVideoProgress,
} from 'react-native-sherpa-onnx/videobuffer';

import { formatResolvedLocation } from '../../components/audioSaveUtils';
import {
  describeFileSource,
  fileSourceFromBundledPath,
} from '../../utils/fileSourceFromUri';
import type { FileioInputSource } from './fileioInputChannels';
import { describeSystemPlayer } from './systemPlayerProbe';
import { describeExportReport } from './exportReport';
import { describeCanvas } from './canvasPresets';
import {
  buildFileioExportPreset,
  presetStillOutputUs,
  type FileioExportPreset,
  type FileioExportPresetId,
} from './fileioExportPresets';

export type { FileioInputSource } from './fileioInputChannels';
export {
  listFileioInputChannels,
  pickFileioInputForChannel,
  resolveBundledCodecSource,
  resolveBundledWavLegacy,
  resolveFileioInputSource,
} from './fileioInputChannels';
export type {
  FileioInputChannelId,
  FileioInputChannelMeta,
  FileioSampleSelection,
} from './fileioInputChannels';
export { fileioSampleMedia } from './fileioInputChannels';

/** Matches the “Audio source” cards on {@link FileIOScreen} (encode only). */
export type AudioSourceChoice =
  | 'liveAudioBuffer'
  | 'offlineAudioBuffer'
  | 'assetAudioFile';

export type FileioOperation = 'probe' | 'decode' | 'encode';

export const FILEIO_OUTPUT_FORMATS: AudioOutputFormat[] = [
  'wav',
  'mp3',
  'flac',
  'aac',
  'm4a',
  'opus',
  'webm',
  'mkv',
  'ogg',
];

export const FILEIO_VIDEO_OUTPUT_FORMATS: VideoExportContainer[] = [
  'mp4',
  'mov',
  'mkv',
  'webm',
];

export const FILEIO_VIDEO_EXPORT_CODECS: VideoExportCodec[] = [
  'h264',
  'hevc',
  'vp9',
];

export const FILEIO_IMAGE_OUTPUT_FORMATS: ImageExportFormat[] = [
  'jpeg',
  'png',
  'webp',
  'heic',
];

/** Payload when the user runs encode (Copy) on the File I/O screen. */
export type FileioCopyInput = {
  destinationKind: FileDestination['kind'];
  audioSource: AudioSourceChoice;
  inputSource: FileSource;
  inputLabel: string;
  outputFormat: AudioOutputFormat;
  outputSampleRateHz?: number;
};

export type FileioCopyResult =
  | {
      status: 'success';
      resolved: ResolvedFileRef;
      encodeElapsedMs: number;
      detail: string;
    }
  | { status: 'canceled' }
  | { status: 'error'; message: string };

export type FileioProbeResult =
  | {
      status: 'success';
      media: 'audio' | 'video' | 'image';
      durationMs?: number;
      durationUs?: number;
      isExact?: boolean;
      inputFormatName?: string;
      codecName?: string;
      detail: string;
      summary: string;
    }
  | { status: 'error'; message: string };

export type FileioDecodeResult =
  | {
      status: 'success';
      media: 'audio' | 'video' | 'image';
      bufferId: string;
      durationMs?: number;
      durationUs?: number;
      decodeElapsedMs: number;
      detail: string;
      summary: string;
      still?: FileioDecodedStill;
    }
  | { status: 'error'; message: string };

export type FileioVideoEncodeInput = {
  destinationKind: FileDestination['kind'];
  inputSource: FileSource;
  inputLabel: string;
  outputFormat: VideoExportContainer;
  codec?: VideoExportCodec;
  /** Longest output side in pixels; 0 or undefined keeps the source size. */
  maxSide?: number;
  decodePolicy?: CodecPolicy;
  encodePolicy?: CodecPolicy;
  /** exportVideo composition (segments, overlay, text, buffer audio). */
  preset?: FileioExportPresetId;
  /** E23: the picture's frame; with `fit` how the clip meets it. */
  canvas?: ExportVideoCanvas;
  fit?: ExportVideoFit;
  /** E25: keep HDR (10-bit HEVC HLG / PQ) instead of tone mapping to SDR. */
  keepHdr?: boolean;
  /** E25: a bundled `.cube` LUT (path inside the app bundle), or none. */
  lutPath?: string;
  lutInputSpace?: 'rec709' | 'appleLog' | 'linear' | 'source';
};

export type FileioImageEncodeInput = {
  destinationKind: FileDestination['kind'];
  inputSource: FileSource;
  inputLabel: string;
  outputFormat: ImageExportFormat;
  decodePolicy?: CodecPolicy;
  encodePolicy?: CodecPolicy;
};

export type FileioDecodeOptions = {
  decodePolicy?: CodecPolicy;
  encodePolicy?: CodecPolicy;
  /** Longest side of the decoded video still; 0 or undefined keeps the source size. */
  maxSide?: number;
  /** Keep the video still on disk and return it. The caller must unlink it. */
  keepStill?: boolean;
  /**
   * Video: render the still of this export composition (segments, overlays,
   * maxSide), at an output time that shows it.
   */
  preset?: FileioExportPresetId;
  container?: VideoExportContainer;
  /** E23: the still of this canvas (`exportVideoFrame` renders the export's frame). */
  canvas?: ExportVideoCanvas;
  fit?: ExportVideoFit;
  /** Audio decode with forceMono off: keep the source channels (interleaved). Default false. */
  keepChannels?: boolean;
};

/** Video still kept after a decode when `keepStill` is set. */
export type FileioDecodedStill = {
  path: string;
  width: number;
  height: number;
  format: string;
  ptsUs: number;
};

export type FileioMedia = 'audio' | 'video' | 'image';

const FS_EXPORT_DIR = `${DocumentDirectoryPath}/SherpaOnnxFileIO/exports`;
const APP_EXPORT_RELATIVE = 'SherpaOnnxFileIO/exports';

function formatElapsedMs(ms: number): string {
  return `${ms.toFixed(ms >= 10 ? 1 : 2)} ms`;
}

function isPickCanceled(err: unknown): boolean {
  if (isErrorWithCode(err) && err.code === errorCodes.OPERATION_CANCELED) {
    return true;
  }
  return false;
}

export function defaultSampleRateForFormat(format: AudioOutputFormat): number {
  return format === 'wav' ? 16000 : 0;
}

export function mimeTypeForFormat(format: AudioOutputFormat): string {
  switch (format) {
    case 'wav':
      return 'audio/wav';
    case 'mp3':
      return 'audio/mpeg';
    case 'flac':
      return 'audio/flac';
    case 'aac':
      return 'audio/aac';
    case 'm4a':
      return 'audio/mp4';
    case 'opus':
      return 'audio/opus';
    case 'ogg':
      return 'audio/ogg';
    case 'webm':
      return 'audio/webm';
    case 'mkv':
      return 'video/x-matroska';
    default:
      return 'application/octet-stream';
  }
}

export function mimeTypeForImageFormat(format: ImageExportFormat): string {
  switch (format) {
    case 'jpeg':
      return 'image/jpeg';
    case 'png':
      return 'image/png';
    case 'webp':
      return 'image/webp';
    case 'heic':
      return 'image/heic';
  }
}

export function mimeTypeForVideoFormat(format: VideoExportContainer): string {
  switch (format) {
    case 'mp4':
      return 'video/mp4';
    case 'mov':
      return 'video/quicktime';
    case 'mkv':
      return 'video/x-matroska';
    case 'webm':
      return 'video/webm';
  }
}

function exportFilename(ext: string, prefix = 'fileio-copy'): string {
  return `${prefix}-${Date.now()}.${ext}`;
}

function isBundledTestPath(rel: string | undefined): rel is string {
  return (
    !!rel &&
    (rel.startsWith('test_codec/') ||
      rel.startsWith('test_wavs/') ||
      rel.startsWith('test_videos/') ||
      rel.startsWith('test_images/'))
  );
}

function looksLikeMissingBundledAsset(nativeMessage: string): boolean {
  const lower = nativeMessage.toLowerCase();
  return (
    lower.includes('apk asset not found') ||
    lower.includes('probe_open_failed') ||
    lower.includes('probe_not_found') ||
    lower.includes('source file not found') ||
    lower.includes('cannot open file') ||
    lower.includes('video_ffmpeg_disabled') ||
    lower.includes('video_file_corrupt')
  );
}

function formatFileioNativeError(
  source: FileSource,
  bundledPath: string | undefined,
  err: unknown
): string {
  const code =
    err instanceof Error &&
    typeof (err as Error & { code?: unknown }).code === 'string'
      ? String((err as Error & { code?: unknown }).code)
      : null;
  const base = err instanceof Error ? err.message : String(err);
  const baseWithCode = code ? `[${code}] ${base}` : base;
  const rel =
    bundledPath ??
    (source.kind === 'app' && source.base === 'files'
      ? source.path
      : undefined);

  if (!isBundledTestPath(rel)) {
    return baseWithCode;
  }

  if (looksLikeMissingBundledAsset(base)) {
    return [
      `Missing bundled file: ${rel}`,
      Platform.OS === 'android'
        ? 'Android: place under example/android/app/src/main/assets/ and use app/apkAsset (not app/files).'
        : 'iOS: place under example/ios/sherpa_models/ and rebuild.',
      'See test_codec/README in assets and sherpa_models.',
      '',
      `Native: ${baseWithCode}`,
    ].join('\n');
  }

  return [
    `Failed for: ${rel}`,
    describeFileSource(source),
    '',
    `Native: ${baseWithCode}`,
  ].join('\n');
}

function formatProbeNullError(
  input: FileioInputSource,
  bundledPath: string | undefined
): string {
  if (isBundledTestPath(bundledPath)) {
    return `Probe returned no metadata: ${bundledPath}`;
  }
  return [
    `Probe returned no metadata for: ${input.label}`,
    describeFileSource(input.fileSource),
  ].join('\n');
}

function isVideoBundledPath(path: string | undefined): boolean {
  return !!path && path.startsWith('test_videos/');
}

function isImageBundledPath(path: string | undefined): boolean {
  return !!path && path.startsWith('test_images/');
}

function buildContentTreeDestination(
  treeOrFolderUri: string,
  filename: string,
  mimeType: string
): FileDestination {
  if (Platform.OS === 'ios') {
    // Keep deterministic behavior: pass unsupported kind directly to SDK.
    return {
      kind: 'contentTree',
      treeUri: 'content://unsupported-on-ios',
      filename,
      mimeType,
    };
  }

  const trimmed = treeOrFolderUri.trim();
  if (trimmed.startsWith('content://')) {
    return {
      kind: 'contentTree',
      treeUri: trimmed,
      filename,
      mimeType,
    };
  }
  throw new Error('Folder picker must return content:// for contentTree.');
}

async function pickContentTreeDestination(
  filename: string,
  mimeType: string
): Promise<FileDestination> {
  const picked = await pickDirectory({ requestLongTermAccess: false });
  const uri = picked.uri?.trim();
  if (!uri) {
    throw new Error('Folder picker did not return a URI.');
  }
  return buildContentTreeDestination(uri, filename, mimeType);
}

async function pickSecurityScopedDestination(): Promise<FileDestination> {
  if (Platform.OS !== 'ios') {
    throw new Error(
      'securityScoped destinations are for iOS. On Android use contentTree or app/fs.'
    );
  }
  const picked = await pick({
    mode: 'open',
    requestLongTermAccess: true,
    type: [types.audio, types.video, types.images],
  });
  const file = picked[0];
  const uri = file?.uri?.trim();
  if (!uri) {
    throw new Error('Document picker did not return a URI.');
  }
  return { kind: 'securityScoped', uri };
}

async function fixedDestinationForKind(
  kind: 'fs' | 'app',
  filename: string
): Promise<FileDestination> {
  if (kind === 'fs') {
    await mkdir(FS_EXPORT_DIR, { NSURLIsExcludedFromBackupKey: false }).catch(
      () => {}
    );
    return { kind: 'fs', path: `${FS_EXPORT_DIR}/${filename}` };
  }
  return {
    kind: 'app',
    base: 'documents',
    path: `${APP_EXPORT_RELATIVE}/${filename}`,
  };
}

type PreparedInput = {
  input: AudioSaveInput;
  dispose: () => Promise<void>;
};

async function prepareAudioSaveInput(
  audioSource: AudioSourceChoice,
  fileSource: FileSource
): Promise<PreparedInput> {
  if (audioSource === 'assetAudioFile') {
    return {
      input: fileSource,
      dispose: async () => {},
    };
  }

  if (audioSource === 'offlineAudioBuffer') {
    const ref = await createOfflineAudioBufferFromFile(fileSource, {
      forceMono: true,
    });
    return {
      input: ref.bufferId,
      dispose: async () => {
        await releasePipelineAudioBuffer(ref.bufferId).catch(() => {});
      },
    };
  }

  const live = await createEmptyLiveAudioBuffer({
    sampleRate: 16000,
    channelCount: 1,
  });
  let ingest: Awaited<ReturnType<typeof ingestFileToLiveAudioBuffer>> | null =
    null;
  try {
    ingest = await ingestFileToLiveAudioBuffer(live.bufferId, fileSource, {
      forceMono: true,
      autoFinalize: false,
    });
    await ingest.done;
    await finalizeLiveAudioBuffer(live.bufferId);
  } catch (e) {
    ingest?.cancel();
    await releasePipelineAudioBuffer(live.bufferId).catch(() => {});
    throw e;
  }

  return {
    input: live.bufferId,
    dispose: async () => {
      await releasePipelineAudioBuffer(live.bufferId).catch(() => {});
    },
  };
}

async function saveViaStagingAndSaveDocuments(
  input: PreparedInput['input'],
  format: AudioOutputFormat,
  outputSampleRateHz: number
): Promise<{ resolved: ResolvedFileRef; encodeElapsedMs: number }> {
  const stagingRel = `fileio-staging/fileio-temp-${Date.now()}.${format}`;
  const stagingDest: FileDestination = {
    kind: 'app',
    base: 'cache',
    path: stagingRel,
  };
  const saveOptions =
    outputSampleRateHz > 0 ? { outputSampleRateHz } : undefined;

  const encodeStartedAt = performance.now();
  const staged = await saveAudioAsFile(input, stagingDest, format, saveOptions);
  const encodeElapsedMs = performance.now() - encodeStartedAt;
  if (staged.kind !== 'fs') {
    throw new Error(
      'Expected a filesystem path from app cache staging; got content URI.'
    );
  }
  const fsPath = staged.path;

  const sourceUri = encodeURI(
    fsPath.startsWith('file://') ? fsPath : `file://${fsPath}`
  );

  const outName = exportFilename(format);
  try {
    const responses = await saveDocuments({
      sourceUris: [sourceUri],
      mimeType: mimeTypeForFormat(format),
      fileName: outName,
    });
    const first = responses[0];
    if (first?.error) {
      throw new Error(first.error);
    }
    const uri = first?.uri?.trim();
    if (!uri) {
      throw new Error('Save dialog did not return a target URI.');
    }
    const resolved: ResolvedFileRef = uri.startsWith('content://')
      ? { kind: 'contentUri', uri }
      : { kind: 'fs', path: decodeURI(uri.replace(/^file:\/\//, '')) };
    return { resolved, encodeElapsedMs };
  } finally {
    await unlink(fsPath).catch(() => {});
  }
}

async function runAudioProbe(
  input: FileioInputSource
): Promise<FileioProbeResult> {
  const duration = await probeAudioFileDuration(input.fileSource);
  const container = await probeAudioFileContainer(input.fileSource);
  if (!duration && !container) {
    return {
      status: 'error',
      message: formatProbeNullError(input, input.bundledPath),
    };
  }
  const lines = ['Media: audio'];
  if (duration) {
    lines.push(
      `Duration: ${(duration.durationUs / 1000).toFixed(1)} ms`,
      `Exact: ${duration.isExact ? 'yes' : 'no'}`
    );
  }
  if (container) {
    lines.push(
      `Container: ${container.inputFormatName}`,
      `Codec: ${container.codecName}`
    );
  }
  lines.push(`Input: ${input.label}`, describeFileSource(input.fileSource));
  const summaryParts = [
    duration ? `${(duration.durationUs / 1000).toFixed(0)} ms` : null,
    container ? `${container.inputFormatName}/${container.codecName}` : null,
  ].filter(Boolean);
  return {
    status: 'success',
    media: 'audio',
    durationMs: duration ? duration.durationUs / 1000 : undefined,
    isExact: duration?.isExact,
    inputFormatName: container?.inputFormatName,
    codecName: container?.codecName,
    detail: lines.join('\n'),
    summary: summaryParts.join(', ') || 'ok',
  };
}

async function runVideoProbe(
  input: FileioInputSource
): Promise<FileioProbeResult> {
  const duration = await probeVideoFileDuration(input.fileSource);
  const container = await probeVideoFileContainer(input.fileSource);
  if (!duration && !container) {
    return {
      status: 'error',
      message: formatProbeNullError(input, input.bundledPath),
    };
  }
  const lines = ['Media: video'];
  if (duration) {
    lines.push(
      `Duration: ${(duration.durationUs / 1000).toFixed(1)} ms (${
        duration.durationUs
      } µs)`,
      `Exact: ${duration.isExact ? 'yes' : 'no'}`
    );
  }
  if (container) {
    lines.push(
      `Container: ${container.inputFormatName}`,
      `Video codec: ${container.codecName}`,
      `Coded size: ${container.codedWidth}×${container.codedHeight}`
    );
    if (container.audioCodecName) {
      lines.push(`Audio codec: ${container.audioCodecName}`);
    }
  }
  lines.push(`Input: ${input.label}`, describeFileSource(input.fileSource));
  const summaryParts = [
    duration ? `${(duration.durationUs / 1000).toFixed(0)} ms` : null,
    container ? `${container.inputFormatName}/${container.codecName}` : null,
  ].filter(Boolean);
  return {
    status: 'success',
    media: 'video',
    durationUs: duration?.durationUs,
    durationMs: duration ? duration.durationUs / 1000 : undefined,
    isExact: duration?.isExact,
    inputFormatName: container?.inputFormatName,
    codecName: container?.codecName,
    detail: lines.join('\n'),
    summary: summaryParts.join(', ') || 'ok',
  };
}

async function runImageProbe(
  input: FileioInputSource
): Promise<FileioProbeResult> {
  const container = await probeImageFileContainer(input.fileSource);
  if (!container) {
    return {
      status: 'error',
      message: formatProbeNullError(input, input.bundledPath),
    };
  }
  const lines = [
    'Media: image',
    `Format: ${container.inputFormatName}`,
    `Codec: ${container.codecName}`,
    `Coded size: ${container.codedWidth}×${container.codedHeight}`,
    `Input: ${input.label}`,
    describeFileSource(input.fileSource),
  ];
  return {
    status: 'success',
    media: 'image',
    inputFormatName: container.inputFormatName,
    codecName: container.codecName,
    detail: lines.join('\n'),
    summary: `${container.inputFormatName} ${container.codedWidth}×${container.codedHeight}`,
  };
}

export async function runFileioProbe(
  input: FileioInputSource,
  media?: FileioMedia
): Promise<FileioProbeResult> {
  try {
    if (media === 'image' || isImageBundledPath(input.bundledPath)) {
      return await runImageProbe(input);
    }
    if (media === 'video' || isVideoBundledPath(input.bundledPath)) {
      return await runVideoProbe(input);
    }
    if (media === 'audio' || input.bundledPath) {
      return await runAudioProbe(input);
    }
    const image = await runImageProbe(input);
    if (image.status === 'success') {
      return image;
    }
    const video = await runVideoProbe(input);
    if (video.status === 'success') {
      return video;
    }
    return await runAudioProbe(input);
  } catch (e) {
    return {
      status: 'error',
      message: formatFileioNativeError(input.fileSource, input.bundledPath, e),
    };
  }
}

async function runAudioDecode(
  input: FileioInputSource,
  options?: FileioDecodeOptions
): Promise<FileioDecodeResult> {
  const startedAt = performance.now();
  const forceMono = !options?.keepChannels;
  const ref = await createOfflineAudioBufferFromFile(input.fileSource, {
    forceMono,
  });
  const decodeElapsedMs = performance.now() - startedAt;
  const { info, bufferId } = ref;
  await releasePipelineAudioBuffer(bufferId).catch(() => {});
  const detail = [
    'Media: audio',
    `decode: ${formatElapsedMs(decodeElapsedMs)}`,
    `bufferId: ${String(bufferId)}`,
    `sampleRate: ${info.sampleRate} Hz`,
    `forceMono: ${forceMono}`,
    `channels: ${info.channelCount}`,
    `samples: ${info.numSamples}`,
    `duration: ${(info.durationUs / 1000).toFixed(1)} ms`,
    `storage: ${info.storageKind ?? 'ram'}`,
    `Input: ${input.label}`,
    describeFileSource(input.fileSource),
  ].join('\n');
  return {
    status: 'success',
    media: 'audio',
    bufferId: String(bufferId),
    durationMs: info.durationUs / 1000,
    decodeElapsedMs,
    detail,
    summary: `decode ${formatElapsedMs(decodeElapsedMs)}, ${(
      info.durationUs / 1000
    ).toFixed(0)} ms audio, ${info.sampleRate} Hz`,
  };
}

function imageSize(uri: string): Promise<{ width: number; height: number }> {
  return new Promise((resolve, reject) => {
    Image.getSize(
      uri,
      (width, height) => resolve({ width, height }),
      (err) => reject(err instanceof Error ? err : new Error(String(err)))
    );
  });
}

function localFileUri(path: string): string {
  return path.startsWith('file://') ? path : `file://${path}`;
}

function resolvedToFileSource(ref: ResolvedFileRef): FileSource {
  return ref.kind === 'fs'
    ? { kind: 'fs', path: ref.path }
    : { kind: 'contentUri', uri: ref.uri };
}

async function runVideoDecode(
  input: FileioInputSource,
  options?: FileioDecodeOptions
): Promise<FileioDecodeResult> {
  const startedAt = performance.now();
  const video = await createOfflineVideoBufferFromFile(input.fileSource, {
    decodePolicy: options?.decodePolicy,
  });
  const frameRel = `SherpaOnnxFileIO/decode-frame-${Date.now()}.jpg`;
  // Batch runs only need a thumbnail; the screen asks for the full size.
  const maxSide = options?.maxSide ?? (options?.keepStill ? 0 : 256);
  let stillPath: string | undefined;
  let keep = false;
  let preset: FileioExportPreset | null = null;
  try {
    let ptsUs = video.info.seekableStartUs ?? 0;
    let compositionOptions: FileioExportPreset['options'] = {};
    if (options?.preset && options.preset !== 'plain') {
      const clipStartUs = ptsUs;
      preset = await buildFileioExportPreset(
        options.preset,
        clipStartUs,
        video.info.seekableEndUs ?? clipStartUs,
        options.container ?? 'mp4'
      );
      compositionOptions = preset.options;
      // With a composition the time is on the output timeline.
      ptsUs = presetStillOutputUs(compositionOptions);
    }
    const still = await exportVideoFrame(
      video,
      ptsUs,
      { kind: 'app', base: 'cache', path: frameRel },
      {
        format: 'jpeg',
        maxSide: maxSide > 0 ? maxSide : undefined,
        encodePolicy: options?.encodePolicy,
        segments: compositionOptions.segments,
        overlays: compositionOptions.overlays,
        canvas: options?.canvas,
        fit: options?.fit,
      }
    );
    const decodeElapsedMs = performance.now() - startedAt;
    if (still.kind === 'fs') {
      stillPath = still.path;
    }
    let decodedStill: FileioDecodedStill | undefined;
    let stillLine = `decoded frame at ${ptsUs} µs (jpeg, discarded)`;
    if (stillPath && options?.keepStill) {
      const size = await imageSize(localFileUri(stillPath));
      decodedStill = {
        path: stillPath,
        width: size.width,
        height: size.height,
        format: 'jpeg',
        ptsUs,
      };
      keep = true;
      stillLine = `still at ${ptsUs} µs${
        preset ? ' (output time, composited)' : ''
      }: ${size.width}×${size.height} jpeg (kept)`;
    }
    const durationUs =
      (video.info.seekableEndUs ?? 0) - (video.info.seekableStartUs ?? 0);
    const detail = [
      'Media: video',
      `decode: ${formatElapsedMs(decodeElapsedMs)}`,
      `bufferId: ${String(video.bufferId)}`,
      `kind: ${video.info.kind}`,
      `frames: ${video.info.frameCount}`,
      `seekable: ${video.info.seekableStartUs ?? 0}–${
        video.info.seekableEndUs ?? 0
      } µs`,
      `audio: ${video.info.audio?.codec ?? 'none'}`,
      stillLine,
      `maxSide: ${maxSide > 0 ? maxSide : 'off'}`,
      `decodePolicy: ${options?.decodePolicy ?? 'preferHardware'}`,
      `encodePolicy: ${options?.encodePolicy ?? 'preferHardware'}`,
      `Input: ${input.label}`,
      describeFileSource(input.fileSource),
    ].join('\n');
    return {
      status: 'success',
      media: 'video',
      bufferId: String(video.bufferId),
      durationUs,
      durationMs: durationUs / 1000,
      decodeElapsedMs,
      detail,
      summary: `decode ${formatElapsedMs(decodeElapsedMs)}, ${
        video.info.frameCount
      } frames`,
      still: decodedStill,
    };
  } finally {
    if (stillPath && !keep) {
      await unlink(stillPath).catch(() => {});
    }
    await releasePipelineVideoBuffer(video).catch(() => {});
    await preset?.release();
  }
}

async function runImageDecode(
  input: FileioInputSource,
  options?: FileioDecodeOptions
): Promise<FileioDecodeResult> {
  const startedAt = performance.now();
  const image = await createOfflineImageBufferFromFiles(input.fileSource, {
    decodePolicy: options?.decodePolicy,
  });
  try {
    const frame = await ensureOfflineImageBufferFrame(image, 0);
    const decodeElapsedMs = performance.now() - startedAt;
    const decoder = frame.decoder
      ? `${frame.decoder.provider} ${frame.decoder.tier}/${frame.decoder.origin}`
      : 'n/a';
    const detail = [
      'Media: image',
      `decode: ${formatElapsedMs(decodeElapsedMs)}`,
      `bufferId: ${String(image.bufferId)}`,
      `frames: ${image.info.frameCount}`,
      `size: ${frame.width}×${frame.height}`,
      `bytes: ${frame.byteSize}`,
      `storage: ${frame.storageKind}`,
      `decoder: ${decoder}`,
      `decodePolicy: ${options?.decodePolicy ?? 'preferHardware'}`,
      `Input: ${input.label}`,
      describeFileSource(input.fileSource),
    ].join('\n');
    return {
      status: 'success',
      media: 'image',
      bufferId: String(image.bufferId),
      decodeElapsedMs,
      detail,
      summary: `decode ${formatElapsedMs(decodeElapsedMs)}, ${frame.width}×${
        frame.height
      }`,
    };
  } finally {
    await releasePipelineImageBuffer(image).catch(() => {});
  }
}

export async function runFileioDecode(
  input: FileioInputSource,
  options?: FileioDecodeOptions,
  media?: FileioMedia
): Promise<FileioDecodeResult> {
  try {
    if (media === 'image' || isImageBundledPath(input.bundledPath)) {
      return await runImageDecode(input, options);
    }
    if (media === 'video' || isVideoBundledPath(input.bundledPath)) {
      return await runVideoDecode(input, options);
    }
    if (media === 'audio' || input.bundledPath) {
      return await runAudioDecode(input, options);
    }
    try {
      return await runImageDecode(input, options);
    } catch {
      try {
        return await runVideoDecode(input, options);
      } catch {
        return await runAudioDecode(input, options);
      }
    }
  } catch (e) {
    return {
      status: 'error',
      message: formatFileioNativeError(input.fileSource, input.bundledPath, e),
    };
  }
}

export async function runFileioCopy(
  input: FileioCopyInput
): Promise<FileioCopyResult> {
  let prepared: PreparedInput | null = null;
  const outputSampleRateHz =
    input.outputSampleRateHz ?? defaultSampleRateForFormat(input.outputFormat);
  const saveOptions =
    outputSampleRateHz > 0 ? { outputSampleRateHz } : undefined;

  try {
    prepared = await prepareAudioSaveInput(
      input.audioSource,
      input.inputSource
    );

    let resolved: ResolvedFileRef | undefined;
    let encodeElapsedMs = 0;

    const encodeToDest = async (dest: FileDestination) => {
      const startedAt = performance.now();
      resolved = await saveAudioAsFile(
        prepared!.input,
        dest,
        input.outputFormat,
        saveOptions
      );
      encodeElapsedMs = performance.now() - startedAt;
    };

    switch (input.destinationKind) {
      case 'fs':
      case 'app': {
        const dest = await fixedDestinationForKind(
          input.destinationKind,
          exportFilename(input.outputFormat)
        );
        await encodeToDest(dest);
        break;
      }
      case 'contentTree': {
        const dest = await pickContentTreeDestination(
          exportFilename(input.outputFormat),
          mimeTypeForFormat(input.outputFormat)
        );
        await encodeToDest(dest);
        break;
      }
      case 'contentUri': {
        if (Platform.OS === 'ios') {
          await encodeToDest({
            kind: 'contentUri',
            uri: 'content://unsupported-on-ios',
          });
          break;
        }
        const staged = await saveViaStagingAndSaveDocuments(
          prepared.input,
          input.outputFormat,
          outputSampleRateHz
        );
        resolved = staged.resolved;
        encodeElapsedMs = staged.encodeElapsedMs;
        break;
      }
      case 'securityScoped': {
        const dest = await pickSecurityScopedDestination();
        await encodeToDest(dest);
        break;
      }
    }

    if (!resolved) {
      throw new Error('encode produced no destination');
    }
    const location = formatResolvedLocation(resolved);
    const detail = [
      `encode: ${formatElapsedMs(encodeElapsedMs)}`,
      `Output: ${location}`,
      `Format: ${input.outputFormat}`,
      outputSampleRateHz > 0
        ? `Sample rate: ${outputSampleRateHz} Hz`
        : 'Sample rate: source',
      `Encode source card: ${input.audioSource}`,
      `File input: ${input.inputLabel}`,
      describeFileSource(input.inputSource),
    ].join('\n');

    return { status: 'success', resolved, encodeElapsedMs, detail };
  } catch (e) {
    if (isPickCanceled(e)) {
      return { status: 'canceled' };
    }
    const bundledPath =
      input.inputSource.kind === 'app' && input.inputSource.base === 'files'
        ? input.inputSource.path
        : undefined;
    const message = formatFileioNativeError(input.inputSource, bundledPath, e);
    return { status: 'error', message };
  } finally {
    await prepared?.dispose();
  }
}

type VideoProgressLog = {
  events: number;
  firstPercent?: number;
  lastPercent?: number;
  lastEncodedUs?: number;
  /** Phases in the order they were reported. */
  phases: string[];
};

function describeProgress(log: VideoProgressLog): string {
  if (log.events === 0) {
    return 'progress events: none';
  }
  return `progress events: ${log.events} (first ${log.firstPercent}%, last ${
    log.lastPercent
  }%, encoded ${log.lastEncodedUs ?? 0} µs)\nprogress phases: ${
    log.phases.join(' → ') || 'none'
  }`;
}

/** Re-open an exported clip and report what the SDK reads back from it. */
async function describeVideoOutput(
  ref: ResolvedFileRef,
  decodePolicy?: CodecPolicy
): Promise<string[]> {
  const source = resolvedToFileSource(ref);
  const lines: string[] = [];
  const step = async (label: string, fn: () => Promise<void>) => {
    try {
      await fn();
    } catch (e) {
      lines.push(`${label}: failed (${e instanceof Error ? e.message : e})`);
    }
  };
  await step('out container', async () => {
    const container = await probeVideoFileContainer(source);
    lines.push(
      container
        ? `out codec: ${container.codecName} (${container.inputFormatName})`
        : 'out codec: unknown',
      container
        ? `out coded size: ${container.codedWidth}×${container.codedHeight}`
        : 'out coded size: unknown'
    );
  });
  await step('out duration', async () => {
    const duration = await probeVideoFileDuration(source);
    lines.push(
      duration
        ? `out duration: ${(duration.durationUs / 1000).toFixed(1)} ms${
            duration.isExact ? '' : ' (estimated)'
          }`
        : 'out duration: unknown'
    );
  });
  let video: Awaited<
    ReturnType<typeof createOfflineVideoBufferFromFile>
  > | null = null;
  await step('out open', async () => {
    video = await createOfflineVideoBufferFromFile(source, { decodePolicy });
    lines.push(`out frames: ${video.info.frameCount}`);
    const audio = video.info.audio;
    lines.push(
      audio
        ? `out audio: ${audio.codec} ${audio.sampleRate} Hz, ${
            audio.channels
          } ch, ${(audio.durationUs / 1000).toFixed(0)} ms`
        : 'out audio: none'
    );
  });
  if (video) {
    const opened = video as Awaited<
      ReturnType<typeof createOfflineVideoBufferFromFile>
    >;
    const probeRel = `SherpaOnnxFileIO/out-probe-${Date.now()}.png`;
    let probePath: string | undefined;
    await step('out upright size', async () => {
      const still = await exportVideoFrame(
        opened,
        opened.info.seekableStartUs ?? 0,
        { kind: 'app', base: 'cache', path: probeRel },
        { format: 'png' }
      );
      if (still.kind === 'fs') {
        probePath = still.path;
        const size = await imageSize(localFileUri(still.path));
        lines.push(`out upright size: ${size.width}×${size.height}`);
      }
    });
    if (probePath) {
      await unlink(probePath).catch(() => {});
    }
    await releasePipelineVideoBuffer(opened).catch(() => {});
  }
  if (ref.kind === 'fs') {
    await step('system player', async () => {
      lines.push(...(await describeSystemPlayer(ref.path)));
    });
  }
  return lines;
}

async function readoutLines(
  ref: ResolvedFileRef,
  progress: VideoProgressLog,
  decodePolicy?: CodecPolicy,
  reportLines: string[] = []
): Promise<string[]> {
  const out = await describeVideoOutput(ref, decodePolicy);
  return [...out, describeProgress(progress), ...reportLines];
}

/** Report readouts of an export, with the expected output size. */
async function exportReportLines(
  video: Awaited<ReturnType<typeof createOfflineVideoBufferFromFile>>,
  result: Awaited<ReturnType<typeof exportVideo>>,
  maxSide: number,
  phases: string[],
  canvas?: ExportVideoCanvas
): Promise<string[]> {
  let expected = null;
  try {
    // The native size function (E23): what the export's encoder is sized with.
    expected = await getExportOutputSize(video, {
      maxSide: maxSide > 0 ? maxSide : undefined,
      canvas,
    });
  } catch {
    // The size check is a readout only.
  }
  return describeExportReport(result.report, expected, phases);
}

export async function runFileioVideoEncode(
  input: FileioVideoEncodeInput
): Promise<FileioCopyResult> {
  let video: Awaited<
    ReturnType<typeof createOfflineVideoBufferFromFile>
  > | null = null;
  const filename = exportFilename(input.outputFormat, 'fileio-video');
  const mime = mimeTypeForVideoFormat(input.outputFormat);
  const maxSide = input.maxSide ?? 0;
  const progress: VideoProgressLog = { events: 0, phases: [] };
  let preset: FileioExportPreset | null = null;
  try {
    video = await createOfflineVideoBufferFromFile(input.inputSource, {
      decodePolicy: input.decodePolicy,
    });
    const clipStartUs = video.info.seekableStartUs ?? 0;
    preset = await buildFileioExportPreset(
      input.preset ?? 'plain',
      clipStartUs,
      video.info.seekableEndUs ?? clipStartUs,
      input.outputFormat,
      video
    );
    const presetLines = [...preset.summary];
    // E25: what the clip is, and what keep-HDR can write here.
    let colourLines: string[] = [];
    try {
      const probe = await probeVideo(input.inputSource);
      const c = probe.color;
      colourLines.push(
        `colour: ${c.curve}, ${c.bitDepth}-bit, H.273 ${c.primaries}/${c.transfer}/${c.matrix}/${c.range}` +
          (c.dolbyVision
            ? `, Dolby Vision ${c.dolbyVision.profile} (compat ${c.dolbyVision.compatibility})`
            : '') +
          (c.masteringDisplay
            ? `, mastered ${c.masteringDisplay.maxLuminance} cd/m2`
            : '') +
          (c.contentLight ? `, MaxCLL ${c.contentLight.maxCll}` : '')
      );
    } catch (e) {
      colourLines.push(`colour: probe failed (${String(e)})`);
    }
    if (input.keepHdr) {
      const support = await getHdrExportSupport();
      colourLines.push(
        `keep HDR: hlg ${support.hlg}, pq ${support.pq}, Dolby Vision ${support.dolbyVision} — ${support.reason}`
      );
    }
    if (input.lutPath) {
      colourLines.push(
        `LUT: ${input.lutPath} (${input.lutInputSpace ?? 'rec709'})`
      );
    }
    presetLines.push(...colourLines);
    const exportOptions = {
      ...preset.options,
      ...(input.keepHdr ? { dynamicRange: 'keepHdr' as const } : {}),
      ...(input.lutPath
        ? {
            lut: {
              source: fileSourceFromBundledPath(input.lutPath),
              inputSpace: input.lutInputSpace,
            },
          }
        : {}),
      codec: input.keepHdr ? ('hevc' as const) : input.codec ?? 'h264',
      maxSide: maxSide > 0 ? maxSide : undefined,
      canvas: input.canvas,
      fit: input.fit,
      decodePolicy: input.decodePolicy,
      encodePolicy: input.encodePolicy,
      onProgress: (e: ExportVideoProgress) => {
        progress.events += 1;
        progress.firstPercent ??= e.percent;
        progress.lastPercent = e.percent;
        progress.lastEncodedUs = e.encodedUs;
        if (progress.phases[progress.phases.length - 1] !== e.phase) {
          progress.phases.push(e.phase);
        }
      },
    };

    let dest: FileDestination;
    switch (input.destinationKind) {
      case 'fs':
      case 'app':
        dest = await fixedDestinationForKind(input.destinationKind, filename);
        break;
      case 'contentTree':
        dest = await pickContentTreeDestination(filename, mime);
        break;
      case 'contentUri': {
        if (Platform.OS === 'ios') {
          dest = { kind: 'contentUri', uri: 'content://unsupported-on-ios' };
          break;
        }
        dest = {
          kind: 'app',
          base: 'cache',
          path: `SherpaOnnxFileIO/staging/${filename}`,
        };
        const encodeStartedAt = performance.now();
        const staged = await exportVideo(
          video,
          dest,
          input.outputFormat,
          exportOptions
        );
        const encodeElapsedMs = performance.now() - encodeStartedAt;
        if (staged.kind !== 'fs') {
          throw new Error(
            'Expected a filesystem path from app cache staging; got content URI.'
          );
        }
        const sourceUri = encodeURI(
          staged.path.startsWith('file://')
            ? staged.path
            : `file://${staged.path}`
        );
        try {
          const responses = await saveDocuments({
            sourceUris: [sourceUri],
            mimeType: mime,
            fileName: filename,
          });
          const first = responses[0];
          if (first?.error) {
            throw new Error(first.error);
          }
          const uri = first?.uri?.trim();
          if (!uri) {
            throw new Error('Save dialog did not return a target URI.');
          }
          const resolved: ResolvedFileRef = uri.startsWith('content://')
            ? { kind: 'contentUri', uri }
            : { kind: 'fs', path: decodeURI(uri.replace(/^file:\/\//, '')) };
          return {
            status: 'success',
            resolved,
            encodeElapsedMs,
            detail: [
              `encode: ${formatElapsedMs(encodeElapsedMs)}`,
              `Output: ${formatResolvedLocation(resolved)}`,
              `Format: ${input.outputFormat}`,
              `Video encode: exportVideo (${input.codec ?? 'h264'})`,
              ...presetLines,
              `maxSide: ${maxSide > 0 ? maxSide : 'off'}`,
              ...(await readoutLines(
                staged,
                progress,
                input.decodePolicy,
                await exportReportLines(
                  video,
                  staged,
                  maxSide,
                  progress.phases,
                  input.canvas
                )
              )),
              `decodePolicy: ${input.decodePolicy ?? 'preferHardware'}`,
              `encodePolicy: ${input.encodePolicy ?? 'preferHardware'}`,
              `File input: ${input.inputLabel}`,
              describeFileSource(input.inputSource),
            ].join('\n'),
          };
        } finally {
          await unlink(staged.path).catch(() => {});
        }
      }
      case 'securityScoped':
        dest = await pickSecurityScopedDestination();
        break;
    }

    const encodeStartedAt = performance.now();
    const resolved = await exportVideo(
      video,
      dest,
      input.outputFormat,
      exportOptions
    );
    const encodeElapsedMs = performance.now() - encodeStartedAt;
    return {
      status: 'success',
      resolved,
      encodeElapsedMs,
      detail: [
        `encode: ${formatElapsedMs(encodeElapsedMs)}`,
        `Output: ${formatResolvedLocation(resolved)}`,
        `Format: ${input.outputFormat}`,
        `Video encode: exportVideo (${input.codec ?? 'h264'})`,
        ...presetLines,
        `maxSide: ${maxSide > 0 ? maxSide : 'off'}`,
        describeCanvas(input.canvas, input.fit),
        ...(await readoutLines(
          resolved,
          progress,
          input.decodePolicy,
          await exportReportLines(
            video,
            resolved,
            maxSide,
            progress.phases,
            input.canvas
          )
        )),
        `decodePolicy: ${input.decodePolicy ?? 'preferHardware'}`,
        `encodePolicy: ${input.encodePolicy ?? 'preferHardware'}`,
        `File input: ${input.inputLabel}`,
        describeFileSource(input.inputSource),
      ].join('\n'),
    };
  } catch (e) {
    if (isPickCanceled(e)) {
      return { status: 'canceled' };
    }
    return {
      status: 'error',
      message: formatFileioNativeError(
        input.inputSource,
        input.inputSource.kind === 'app' ? input.inputSource.path : undefined,
        e
      ),
    };
  } finally {
    if (video) {
      await releasePipelineVideoBuffer(video).catch(() => {});
    }
    await preset?.release();
  }
}

export async function runFileioImageEncode(
  input: FileioImageEncodeInput
): Promise<FileioCopyResult> {
  let image: Awaited<
    ReturnType<typeof createOfflineImageBufferFromFiles>
  > | null = null;
  const ext = input.outputFormat === 'jpeg' ? 'jpg' : input.outputFormat;
  const filename = exportFilename(ext, 'fileio-image');
  const mime = mimeTypeForImageFormat(input.outputFormat);
  try {
    image = await createOfflineImageBufferFromFiles(input.inputSource, {
      decodePolicy: input.decodePolicy,
    });

    let dest: FileDestination;
    switch (input.destinationKind) {
      case 'fs':
      case 'app':
        dest = await fixedDestinationForKind(input.destinationKind, filename);
        break;
      case 'contentTree':
        dest = await pickContentTreeDestination(filename, mime);
        break;
      case 'contentUri': {
        if (Platform.OS === 'ios') {
          dest = { kind: 'contentUri', uri: 'content://unsupported-on-ios' };
          break;
        }
        dest = {
          kind: 'app',
          base: 'cache',
          path: `SherpaOnnxFileIO/staging/${filename}`,
        };
        const encodeStartedAt = performance.now();
        const staged = await exportOfflineImageBufferFrame(image, 0, dest, {
          format: input.outputFormat,
          encodePolicy: input.encodePolicy,
        });
        const encodeElapsedMs = performance.now() - encodeStartedAt;
        if (staged.kind !== 'fs') {
          throw new Error(
            'Expected a filesystem path from app cache staging; got content URI.'
          );
        }
        const sourceUri = encodeURI(
          staged.path.startsWith('file://')
            ? staged.path
            : `file://${staged.path}`
        );
        try {
          const responses = await saveDocuments({
            sourceUris: [sourceUri],
            mimeType: mime,
            fileName: filename,
          });
          const first = responses[0];
          if (first?.error) {
            throw new Error(first.error);
          }
          const uri = first?.uri?.trim();
          if (!uri) {
            throw new Error('Save dialog did not return a target URI.');
          }
          const resolved: ResolvedFileRef = uri.startsWith('content://')
            ? { kind: 'contentUri', uri }
            : { kind: 'fs', path: decodeURI(uri.replace(/^file:\/\//, '')) };
          return {
            status: 'success',
            resolved,
            encodeElapsedMs,
            detail: [
              `encode: ${formatElapsedMs(encodeElapsedMs)}`,
              `Output: ${formatResolvedLocation(resolved)}`,
              `Format: ${input.outputFormat}`,
              `Image encode: exportOfflineImageBufferFrame`,
              `decodePolicy: ${input.decodePolicy ?? 'preferHardware'}`,
              `encodePolicy: ${input.encodePolicy ?? 'preferHardware'}`,
              `File input: ${input.inputLabel}`,
              describeFileSource(input.inputSource),
            ].join('\n'),
          };
        } finally {
          await unlink(staged.path).catch(() => {});
        }
      }
      case 'securityScoped':
        dest = await pickSecurityScopedDestination();
        break;
    }

    const encodeStartedAt = performance.now();
    const resolved = await exportOfflineImageBufferFrame(image, 0, dest, {
      format: input.outputFormat,
      encodePolicy: input.encodePolicy,
    });
    const encodeElapsedMs = performance.now() - encodeStartedAt;
    return {
      status: 'success',
      resolved,
      encodeElapsedMs,
      detail: [
        `encode: ${formatElapsedMs(encodeElapsedMs)}`,
        `Output: ${formatResolvedLocation(resolved)}`,
        `Format: ${input.outputFormat}`,
        `Image encode: exportOfflineImageBufferFrame`,
        `decodePolicy: ${input.decodePolicy ?? 'preferHardware'}`,
        `encodePolicy: ${input.encodePolicy ?? 'preferHardware'}`,
        `File input: ${input.inputLabel}`,
        describeFileSource(input.inputSource),
      ].join('\n'),
    };
  } catch (e) {
    if (isPickCanceled(e)) {
      return { status: 'canceled' };
    }
    return {
      status: 'error',
      message: formatFileioNativeError(
        input.inputSource,
        input.inputSource.kind === 'app' ? input.inputSource.path : undefined,
        e
      ),
    };
  } finally {
    if (image) {
      await releasePipelineImageBuffer(image).catch(() => {});
    }
  }
}
