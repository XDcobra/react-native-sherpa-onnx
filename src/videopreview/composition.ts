import type { AudioMixer, MixPlan } from '../audiomix/types';
import {
  flattenExportSegments,
  normalizeExportOverlays,
  normalizeExportSegments,
} from '../videobuffer';
import type {
  ExportVideoOverlay,
  ExportVideoSegment,
} from '../videobuffer/types';
import { VideoPreviewError, VideoPreviewErrorCode } from './types';
import type { VideoPreviewComposition } from './types';

/** What `videoPreviewSetComposition` takes natively (the wire form of a `VideoPreviewComposition`). */
export interface NativeComposition {
  /** `[fromUs, toUs, blankUs]` per segment; empty = the whole clip. */
  segments: number[];
  overlays: ExportVideoOverlay[];
  audio: 'track' | 'none' | 'mix';
}

/** The sound of a composition, resolved: the mix (plan or mixer) when it has one. */
export interface ResolvedCompositionAudio {
  kind: 'track' | 'none' | 'mix';
  mix?: MixPlan | AudioMixer;
}

function invalid(message: string, cause?: unknown): VideoPreviewError {
  return new VideoPreviewError(
    VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
    message,
    cause
  );
}

/**
 * Validates a composition (the same rules as `exportVideo`'s segments and
 * overlays) and turns it into the native wire form.
 * @throws {VideoPreviewError} `VIDEO_PREVIEW_INVALID_ARGUMENT`
 */
export function encodeComposition(
  c: VideoPreviewComposition
): NativeComposition & { resolved: ResolvedCompositionAudio } {
  if (c == null || typeof c !== 'object') {
    throw invalid('composition must be an object');
  }
  let segments: ExportVideoSegment[] | undefined;
  let overlays: ExportVideoOverlay[] | undefined;
  try {
    segments = normalizeExportSegments(c.segments);
    overlays = normalizeExportOverlays(c.overlays);
  } catch (e) {
    throw invalid(e instanceof Error ? e.message : String(e), e);
  }
  const audio = c.audio;
  let resolved: ResolvedCompositionAudio = { kind: 'track' };
  if (audio !== undefined) {
    if (audio === null || typeof audio !== 'object') {
      throw invalid('composition.audio must be an object');
    }
    if (
      'mix' in audio &&
      (audio.source === undefined || audio.source === 'mix')
    ) {
      if (audio.mix == null || typeof audio.mix !== 'object') {
        throw invalid(
          'composition.audio.mix must be a MixPlan or an AudioMixer'
        );
      }
      resolved = { kind: 'mix', mix: audio.mix };
    } else if (
      'source' in audio &&
      (audio.source === 'track' || audio.source === 'none')
    ) {
      resolved = { kind: audio.source };
    } else {
      throw invalid(
        "composition.audio.source must be 'track', 'none' or 'mix' (a buffer plays through a mix plan)"
      );
    }
  }
  return {
    segments: segments ? flattenExportSegments(segments) : [],
    overlays: overlays ?? [],
    audio: resolved.kind,
    resolved,
  };
}
