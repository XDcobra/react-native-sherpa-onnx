import type { PublicLanguageHint } from '../model-languages';
import type {
  AlignmentDetectPaths,
  AudioTaggingDetectPaths,
  DiarizationDetectPaths,
  EnhancementDetectPaths,
  KwsDetectPaths,
  LanguageIdDetectPaths,
  OcrDetectPaths,
  PunctuationDetectPaths,
  SeparationDetectPaths,
  SpeakerEmbeddingDetectPaths,
  SttDetectPaths,
  TtsDetectPaths,
  VadDetectPaths,
} from '../detect/detectPathKeys';
import type {
  Quantization,
  QuantizationPreference,
  SizeTier,
} from '../download/types';

export type { Quantization, QuantizationPreference, SizeTier };

export function normalizeQuantization(raw: unknown): Quantization | undefined {
  if (typeof raw !== 'string' || raw.trim().length === 0) return undefined;
  const lower = raw.trim().toLowerCase();
  if (
    lower === 'int8' ||
    lower === 'int8-quantized' ||
    lower === 'fp16' ||
    lower === 'int4' ||
    lower === 'uint8' ||
    lower === 'fp32' ||
    lower === 'bf16' ||
    lower === 'q8' ||
    lower === 'q4f16'
  ) {
    return lower as Quantization;
  }
  return 'unknown';
}

// ─── Detection source (shared across all feature detectors) ──────────────

/** How native detection chose the model kind (mirrors C++ DetectionSource). */
export const DETECTION_SOURCES = [
  'fileListing',
  'dirName',
  'fallbackOrder',
  'explicitModelType',
  'nameOnly',
  'curatedCatalog',
] as const;

export type DetectionSource = (typeof DETECTION_SOURCES)[number];

export function isDetectionSource(s: string): s is DetectionSource {
  return (DETECTION_SOURCES as readonly string[]).includes(s);
}

// ─── Detected model entry (shared) ──────────────────────────────────────

/** One detected model stack under a model directory (native may return unknown `type` strings). */
export type DetectedModelEntry = {
  type: string;
  modelDir: string;
};

// ─── Base detect result (shared across TTS, Alignment, future features) ─

export interface ModelDetectResultBase {
  success: boolean;
  /** Native validation/detect failure message. */
  error?: string;
  detectedModels: DetectedModelEntry[];
  /** Primary detected kind string. */
  modelType?: string;
  /**
   * Whether the detected model supports streaming inference.
   * For STT: supplied by native detection with online-compatibility guard
   * (safe ORT metadata/shape inspection; falls back to heuristic in name-only mode).
   * For TTS: always `true`.
   * For Enhancement: supplied by native detection with online-compatibility preflight
   * (`success=false` can still occur in name-only heuristic mode).
   * For Punctuation: `true` for CNN-BiLSTM (online) when the ORT preflight passes; `false` for
   * offline CT-Transformer; heuristics mirror Enhancement when files are not on disk.
   * For Alignment: always `false`.
   */
  isStreaming: boolean;
  /** Normalized primary hints (`iso6391Hint`); from native heuristics + SDK fallback. */
  languages?: PublicLanguageHint[];
  /** fp16, int8, int8-quantized, int4, uint8, fp32, bf16, q8, q4f16, unknown — from name heuristics or file detection. */
  quantization?: Quantization;
  /** Trace of how native detection chose the model kind. */
  detectionSources?: readonly DetectionSource[];
}

// ─── TTS extension ──────────────────────────────────────────────────────

export type TtsLexiconLanguage = {
  id: string;
  path: string;
};

export interface TtsDetectModelResult extends ModelDetectResultBase {
  /** tiny, small, medium, large, unknown — from name heuristics. */
  sizeTier?: string;
  /**
   * Lexicon files detected on disk (`lexicon.txt`, `lexicon-*.txt`).
   * Use with init `lexiconLanguageId` (vits/matcha/kokoro/kitten/zipvoice). Not pocket/supertonic.
   * Not the same as catalog `languages` hints.
   */
  lexiconLanguages?: ReadonlyArray<TtsLexiconLanguage>;
  /** Resolved non-empty path keys from native file-based detection. */
  paths?: Readonly<TtsDetectPaths>;
  /**
   * Number of voices (speaker ids `0 .. numSpeakers - 1`), read from the model
   * files without loading the engine: ONNX `n_speakers` metadata for vits,
   * matcha, kokoro and kitten, the `voice.bin` header for supertonic. Same
   * value as `tts.getNumSpeakers()`; `0` or `1` means one voice. Omitted for
   * zipvoice and pocket (they clone a voice from reference audio), for
   * name-only detection (no `modelDir`) and when the files cannot be read.
   */
  numSpeakers?: number;
}

// ─── STT extension ──────────────────────────────────────────────────────

export interface SttDetectModelResult extends ModelDetectResultBase {
  /** True when model targets unsupported hardware-specific acceleration (RK35xx, Ascend, CANN). */
  isHardwareSpecificUnsupported?: boolean;
  /** Resolved non-empty path keys from native file-based detection. */
  paths?: Readonly<SttDetectPaths>;
}

// ─── Enhancement extension ─────────────────────────────────────────────

export interface EnhancementDetectModelResult extends ModelDetectResultBase {
  /** Resolved model file paths from detection. */
  paths?: Readonly<EnhancementDetectPaths>;
}

// ─── Speaker embedding extension ───────────────────────────────────────

export interface SpeakerEmbeddingDetectModelResult
  extends ModelDetectResultBase {
  /** Resolved embedding extractor ONNX path from detection. */
  paths?: Readonly<SpeakerEmbeddingDetectPaths>;
}

// ─── Diarization extension ─────────────────────────────────────────────

export interface DiarizationDetectModelResult extends ModelDetectResultBase {
  /** Resolved segmentation ONNX path and optional metadata JSON from detection. */
  paths?: Readonly<DiarizationDetectPaths>;
}

// ─── Source separation extension ───────────────────────────────────────

export interface SeparationDetectModelResult extends ModelDetectResultBase {
  /** Spleeter: vocals + accompaniment; UVR: single model ONNX. */
  paths?: Readonly<SeparationDetectPaths>;
}

// ─── Alignment extension ────────────────────────────────────────────────

export interface AlignmentDetectModelResult extends ModelDetectResultBase {
  /**
   * Resolved paths from detection.
   * `model` is the ONNX; `vocab` is optional sidecar HF vocab.json.
   */
  paths?: Readonly<AlignmentDetectPaths>;
}

// ─── OCR extension ──────────────────────────────────────────────────────

export interface OcrDetectModelResult extends ModelDetectResultBase {
  /**
   * Always `false` — OCR packs are offline multi-file layouts (no streaming
   * session contract; no ORT online-guard).
   */
  // isStreaming from base
  /** tiny / small / medium / large / unknown — from pack basename heuristics. */
  sizeTier?: SizeTier;
  paths?: Readonly<OcrDetectPaths>;
}

// ─── VAD extension ──────────────────────────────────────────────────────

export interface VadDetectModelResult extends ModelDetectResultBase {
  /** Resolved model file path from detection. */
  paths?: Readonly<VadDetectPaths>;
}

// ─── Punctuation extension ────────────────────────────────────────────────

export interface PunctuationDetectModelResult extends ModelDetectResultBase {
  /** Resolved paths (offline: ct_transformer; online: cnn_bilstm + bpe_vocab). */
  paths?: Readonly<PunctuationDetectPaths>;
}

// ─── Spoken language identification (SLID) extension ───────────────────

export interface LanguageIdDetectModelResult extends ModelDetectResultBase {
  /** Resolved model files (encoder + decoder ONNX). */
  paths?: Readonly<LanguageIdDetectPaths>;
}

// ─── Keyword spotting extension ────────────────────────────────────────

export interface KwsDetectModelResult extends ModelDetectResultBase {
  /** Resolved online transducer files plus the required keyword list. */
  paths?: Readonly<KwsDetectPaths>;
}

// ─── Audio tagging extension ───────────────────────────────────────────

export interface AudioTaggingDetectModelResult extends ModelDetectResultBase {
  /** Resolved offline pack files (ONNX model + class_labels_indices.csv). */
  paths?: Readonly<AudioTaggingDetectPaths>;
}
