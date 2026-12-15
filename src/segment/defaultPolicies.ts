import type { SegmentationPolicy } from './engine-types';

const ENERGY_SILENCE_BASE = {
  evaluator: 'speech_energy_silence',
  silenceThresholdMs: 500,
  energyThresholdDb: -40,
  hangoverMs: 300,
} as const;

/**
 * Default speech segmentation for offline pipelines (STT, VAD, enhancement, separation):
 * energy/silence, segments 1 s to 120 s.
 */
export const DEFAULT_SPEECH_SEGMENTATION_POLICY: SegmentationPolicy =
  Object.freeze({
    ...ENERGY_SILENCE_BASE,
    minSegmentMs: 1000,
    maxSegmentMs: 120000,
  });

/**
 * Default speech segmentation capped at 30 s per segment: live buffers (a live worker must emit
 * within a bounded delay) and the offline audio orchestrator.
 */
export const DEFAULT_LIVE_SPEECH_SEGMENTATION_POLICY: SegmentationPolicy =
  Object.freeze({
    ...ENERGY_SILENCE_BASE,
    minSegmentMs: 1000,
    maxSegmentMs: 30000,
  });

/**
 * Default speech segmentation for classifiers that need a short, bounded window (audio tagging,
 * language identification): segments 1.5 s to 25 s.
 */
export const DEFAULT_SHORT_SPEECH_SEGMENTATION_POLICY: SegmentationPolicy =
  Object.freeze({
    ...ENERGY_SILENCE_BASE,
    minSegmentMs: 1500,
    maxSegmentMs: 25000,
  });

/** Default text segmentation for long-form text: sentence boundaries, at most 2000 characters. */
export const DEFAULT_TEXT_SEGMENTATION_POLICY: SegmentationPolicy =
  Object.freeze({
    evaluator: 'text_synthetic_auto',
    sentenceBoundary: true,
    maxLengthChars: 2000,
  });

/**
 * Default text segmentation for engines that take short inputs (TTS, punctuation, the offline
 * text orchestrator): sentence boundaries, at most 500 characters.
 */
export const DEFAULT_SHORT_TEXT_SEGMENTATION_POLICY: SegmentationPolicy =
  Object.freeze({
    evaluator: 'text_synthetic_auto',
    sentenceBoundary: true,
    maxLengthChars: 500,
  });
