/**
 * Segmentation contract: cross-domain linkage types.
 *
 * SegmentLink connects text and speech segments and is feature-agnostic
 * (alignment, TTS tracking, STT attribution, subtitle timing, etc.).
 */

export type SegmentLinkType =
  | 'alignment'
  | 'proportional'
  | 'vad_assisted'
  | 'sequential'
  | 'tts_produced'
  | 'stt_produced'
  | 'user_defined';

export interface SegmentLink {
  linkId: string;
  textSegmentId: string;
  speechSegmentId: string;
  linkType: SegmentLinkType;
  confidence?: number;
  meta?: Record<string, unknown>;
}

/**
 * Handle-only contract for native-held link maps.
 * Defines types only.
 */
export interface SegmentLinkMapRef {
  linkMapId: string;
}

export interface SegmentLinkMapInfo {
  linkMapId: string;
  linkCount: number;
  textBufferId?: string;
  audioBufferId?: string;
}

/** Error codes of the segment link map API. */
export const SegmentLinkErrorCode = {
  INTERNAL_ERROR: 'SEGMENT_LINK_INTERNAL_ERROR',
  INVALID: 'SEGMENT_LINK_INVALID',
  MAP_NOT_FOUND: 'SEGMENT_LINK_MAP_NOT_FOUND',
} as const;

export type SegmentLinkErrorCode =
  (typeof SegmentLinkErrorCode)[keyof typeof SegmentLinkErrorCode];
