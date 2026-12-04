import { VideoPreviewError, VideoPreviewErrorCode } from './types';
import type { VideoPreviewErrorCodeValue } from './types';
import { VideoBufferErrorCode } from '../videobuffer/types';
import type { VideoPreviewPlayerOptions } from './types';
import { normalizeVideoTexts } from '../videobuffer/texts';

export function asVideoPreviewPlayerId(
  id: string
): string & { readonly __brand: 'VideoPreviewPlayerId' } {
  return id as string & { readonly __brand: 'VideoPreviewPlayerId' };
}

export function validateCreateOptions(
  options?: VideoPreviewPlayerOptions
): void {
  if (options == null) {
    return;
  }
  if (options.startAtUs != null && !Number.isFinite(options.startAtUs)) {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      'startAtUs must be finite'
    );
  }
  if (
    options.renderer != null &&
    options.renderer !== 'auto' &&
    options.renderer !== 'compositor' &&
    options.renderer !== 'platform'
  ) {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      "renderer must be 'auto', 'compositor' or 'platform'"
    );
  }
  if (options.texts != null) {
    try {
      normalizeVideoTexts(options.texts, 'texts', { fontFileKind: 'fs' });
    } catch (e) {
      throw new VideoPreviewError(
        VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
        e instanceof Error ? e.message : 'invalid texts',
        e
      );
    }
    if (options.texts.length > 0 && options.renderer === 'platform') {
      throw new VideoPreviewError(
        VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
        "texts are drawn by the compositor renderer, not renderer: 'platform'"
      );
    }
  }
  if (
    options.volume != null &&
    (!Number.isFinite(options.volume) ||
      options.volume < 0 ||
      options.volume > 1)
  ) {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      'volume must be a finite number in [0, 1]'
    );
  }
  if (options.progressIntervalMs != null) {
    if (
      !Number.isFinite(options.progressIntervalMs) ||
      options.progressIntervalMs < 50 ||
      options.progressIntervalMs > 5000
    ) {
      throw new VideoPreviewError(
        VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
        'progressIntervalMs must be in [50, 5000]'
      );
    }
  }
  // Finite numbers only: NaN / Infinity cannot cross as JSON, and the native
  // side would then read none of the options.
  if (
    options.live?.targetLatencyMs != null &&
    (!Number.isFinite(options.live.targetLatencyMs) ||
      options.live.targetLatencyMs < 0)
  ) {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      'live.targetLatencyMs must be a finite number >= 0'
    );
  }
  if (
    options.live?.maxLatencyMs != null &&
    (!Number.isFinite(options.live.maxLatencyMs) ||
      options.live.maxLatencyMs < 0)
  ) {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      'live.maxLatencyMs must be a finite number >= 0'
    );
  }
  const target = options.live?.targetLatencyMs ?? 1000;
  const maxL = options.live?.maxLatencyMs;
  if (maxL != null && maxL <= target) {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      'live.maxLatencyMs must be > targetLatencyMs'
    );
  }
}

export function validateSeekUs(positionUs: number): void {
  if (!Number.isFinite(positionUs)) {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      'positionUs must be finite'
    );
  }
}

export function validateVolume(volume: number): void {
  if (!Number.isFinite(volume) || volume < 0 || volume > 1) {
    throw new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      'volume must be in [0, 1]'
    );
  }
}

/** Codes of the shared description checks (export and preview) that mean a bad argument here. */
const ARGUMENT_CODES = new Set<string>([
  VideoBufferErrorCode.INVALID_ARGUMENT,
  'AUDIO_MIX_INVALID_PLAN',
]);

const KNOWN_CODES: ReadonlySet<string> = new Set<string>([
  ...Object.values(VideoPreviewErrorCode),
  ...Object.values(VideoBufferErrorCode),
]);

/**
 * A native error code as the preview reports it: a preview or video buffer code
 * stays as it is, anything else is `VIDEO_PREVIEW_INVALID_STATE`.
 */
export function toPreviewErrorCode(code: unknown): VideoPreviewErrorCodeValue {
  return typeof code === 'string' && KNOWN_CODES.has(code)
    ? (code as VideoPreviewErrorCodeValue)
    : VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_STATE;
}

export function nativeErrorToPreview(e: unknown): VideoPreviewError {
  if (e instanceof VideoPreviewError) {
    return e;
  }
  const err = e as { code?: string; message?: string };
  // The composition checks shared with `exportVideo` throw plain errors whose
  // message starts with their code.
  const prefixed =
    typeof err.message === 'string'
      ? /^([A-Z][A-Z0-9_]+):/.exec(err.message)?.[1]
      : undefined;
  const raw = err.code ?? prefixed;
  if (raw != null && ARGUMENT_CODES.has(raw)) {
    return new VideoPreviewError(
      VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      err.message ?? raw,
      e
    );
  }
  // Codes of the preview and of the video buffer pass through as they are;
  // anything else (an unknown native code) is an invalid state, the original
  // stays in `cause`.
  return new VideoPreviewError(
    toPreviewErrorCode(raw),
    err.message ?? raw ?? 'video preview failed',
    e
  );
}
