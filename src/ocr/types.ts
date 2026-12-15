import type { QuantizationPreference } from '../download/types';
import type { FileSource } from '../fileio/types';
import type { OfflineImageBufferIdSource } from '../imagebuffer/types';
import type {
  OfflineTextBufferIdSource,
  TextSpatialSpanLevel,
} from '../textbuffer/types';
import type { OcrCustomConfig } from './customConfig';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

/** Public OCR model types. `auto` resolves via layout detect. */
export type OcrModelType =
  | 'auto'
  | 'ppocr'
  | 'doctr'
  | 'doc_vlm'
  | 'nemotron_parse'
  | 'paddleocr_vl';
/** A loaded OCR engine's model type (`OcrBackend::Family()` natively). */
export type OcrConcreteModelType = Exclude<OcrModelType, 'auto'>;

/** Runtime model-type array + guard (parallel TTS pattern). */
export const OCR_MODEL_TYPES: readonly OcrModelType[] = [
  'ppocr',
  'doctr',
  'doc_vlm',
  'nemotron_parse',
  'paddleocr_vl',
  'auto',
] as const;

export function isOcrModelType(s: string): s is OcrModelType {
  return (OCR_MODEL_TYPES as readonly string[]).includes(s);
}

/** Axis-aligned rectangle in decoded-frame pixels (same space as span quads). */
export interface OcrPixelRect {
  x: number;
  y: number;
  width: number;
  height: number;
}

export type OcrInstructionModelType =
  | 'doc_vlm'
  | 'nemotron_parse'
  | 'paddleocr_vl';

/** Granite `element/chart` emits `<unknown>` on 3/3 HF fixtures. */
export type OcrDocVlmElement = 'table' | 'formula' | 'code';
export type OcrDocVlmInstruction =
  | { task: 'page' }
  | { task: 'element'; element: OcrDocVlmElement }
  | { task: 'regionText'; region: OcrPixelRect }
  | { task: 'identifyElement'; region: OcrPixelRect };

/** Only `markdown_none_pic` is in the public union. */
export type OcrNemotronParseLayout = 'none';
export type OcrNemotronParseOutput = {
  text: 'markdown';
  layout: 'none';
  textInPictures: true;
};
export type OcrNemotronParseInstruction = {
  task: 'page';
  output: OcrNemotronParseOutput;
};

export type OcrPaddleocrVlInstruction = { task: OcrPaddleocrVlTask };

export type OcrInstructionOf<F extends OcrInstructionModelType> = {
  doc_vlm: OcrDocVlmInstruction;
  nemotron_parse: OcrNemotronParseInstruction;
  paddleocr_vl: OcrPaddleocrVlInstruction;
}[F];

export type OcrTaskOf<F extends OcrInstructionModelType> =
  OcrInstructionOf<F>['task'];

export const OCR_DEFAULT_INSTRUCTIONS: {
  [F in OcrInstructionModelType]: OcrInstructionOf<F>;
} = {
  doc_vlm: { task: 'page' },
  nemotron_parse: {
    task: 'page',
    output: { text: 'markdown', layout: 'none', textInPictures: true },
  },
  paddleocr_vl: { task: 'ocr' },
};

export interface OcrCapabilitiesOf<F extends OcrConcreteModelType> {
  modelType: F;
  tasks: F extends OcrInstructionModelType
    ? readonly OcrTaskOf<F>[]
    : readonly [];
  granularities: readonly TextSpatialSpanLevel[];
  supportsCrop: true;
  producesElements: boolean;
}

/** The native table. createOcr checks native reports a subset of these. */
export const OCR_CAPABILITIES = {
  ppocr: {
    modelType: 'ppocr',
    tasks: [] as const,
    granularities: ['line'] as const,
    supportsCrop: true,
    producesElements: false,
  },
  doctr: {
    modelType: 'doctr',
    tasks: [] as const,
    granularities: ['line'] as const,
    supportsCrop: true,
    producesElements: false,
  },
  doc_vlm: {
    modelType: 'doc_vlm',
    tasks: ['page', 'element', 'regionText', 'identifyElement'] as const,
    granularities: ['line', 'block'] as const,
    supportsCrop: true,
    producesElements: true,
  },
  nemotron_parse: {
    modelType: 'nemotron_parse',
    tasks: ['page'] as const,
    granularities: ['line'] as const,
    supportsCrop: true,
    producesElements: true,
  },
  paddleocr_vl: {
    modelType: 'paddleocr_vl',
    tasks: ['ocr', 'table', 'formula', 'chart', 'seal', 'spotting'] as const,
    granularities: ['line'] as const,
    supportsCrop: true,
    producesElements: false,
  },
} as const satisfies { [F in OcrConcreteModelType]: OcrCapabilitiesOf<F> };

/** Known OCR recognize phases. Families may emit additional strings. */
export const OCR_PROGRESS_PHASES = [
  'preprocess',
  'patch',
  'vision',
  'embed',
  'prefill',
  'decode',
  'detect',
  'recognize',
  'parse',
] as const;

export type OcrProgressPhase =
  | (typeof OCR_PROGRESS_PHASES)[number]
  | (string & {});

/** Native→JS OCR progress coalesce. Matches download progress (200ms). */
export const OCR_PROGRESS_MIN_INTERVAL_MS = 200;

export type OcrProgress = {
  phase: OcrProgressPhase;
  done: number;
  /** 0 = indeterminate (phase label only; no percent). */
  total: number;
  frameIndex: number;
  frameCount: number;
};

/** Native `SherpaOnnxOcrProgress` event payload. */
export type OcrProgressNativeEvent = {
  operationId: string;
  done: number;
  total: number;
  phase: string;
  frameIndex?: number;
  frameCount?: number;
};

/** Shared by ppocr and doctr (both DB detectors). */
export interface OcrDbDetectorOptions {
  /** Detector box threshold (a negative value = the family default). Default: -1 */
  detBoxThresh?: number;
  /** Detector box score threshold (a negative value = the family default). Default: -1 */
  detBoxScoreThresh?: number;
  /** Detector unclip ratio. Default: 1.5 */
  detUnclipRatio?: number;
}

export interface OcrPpocrOptions extends OcrDbDetectorOptions {
  /** Longest side of the detector input (whole number, below 1 = the default). Default: 960 */
  maxSideLen?: number;
  /** Run the text orientation classifier when the pack has one. Default: true */
  enableOrientationClassifier?: boolean;
}

/**
 * Shared VLM generation cap (`doc_vlm` / `nemotron_parse` / `paddleocr_vl`).
 * Omit or `0` → backend default (8192). Not valid on `ppocr` / `doctr`.
 */
export type OcrVlmOptions = {
  /** Whole number >= 0 (`0` = the family default, 8192). Default: 0 */
  maxNewTokens?: number;
};

/** Official PaddleOCR-VL `smart_resize` pixel bounds. */
export const PADDLEOCR_VL_MIN_PIXELS = 112896;
export const PADDLEOCR_VL_OFFICIAL_MAX_PIXELS = 1003520;
export const PADDLEOCR_VL_SPOTTING_MAX_PIXELS = 1605632;
/** Phone-oriented cap (512 visual tokens). Pass via `paddleocrVl.maxPixels`. */
export const PADDLEOCR_VL_MOBILE_MAX_PIXELS = 401408;

/** Official PaddleOCR-VL control-prompt task. Omit → `'ocr'`. */
export type OcrPaddleocrVlTask =
  | 'ocr'
  | 'table'
  | 'formula'
  | 'chart'
  | 'seal'
  | 'spotting';

export type OcrPaddleocrVlOptions = {
  /**
   * `smart_resize` area cap applied as `min(cap, taskDefault)`.
   * Omit or `0` → the task default (`PADDLEOCR_VL_OFFICIAL_MAX_PIXELS`, or
   * {@link PADDLEOCR_VL_SPOTTING_MAX_PIXELS} for spotting).
   * Recognize-time task lives on {@link OcrRecognizeOptionsOf} `instruction`.
   * Whole number >= 0. Default: 0
   */
  maxPixels?: number;
};

type OcrInitShared = {
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  /** Inference threads (whole number, below 1 = the default). Default: 4 */
  numThreads?: number;
};

type OcrInitFolderShared = OcrInitShared & {
  modelSource: FileSource;
  quantization?: QuantizationPreference;
};

type OcrVlmInitFields = {
  maxNewTokens?: number;
};

export type OcrInitializeOptionsAuto = OcrInitFolderShared &
  OcrVlmInitFields & {
    initMode?: 'auto';
    modelType?: 'auto';
    ppocr?: OcrPpocrOptions;
    doctr?: OcrDbDetectorOptions;
    paddleocrVl?: OcrPaddleocrVlOptions;
  };

export type OcrInitializeOptionsPpocr = OcrInitFolderShared & {
  initMode?: 'auto';
  modelType: 'ppocr';
  ppocr?: OcrPpocrOptions;
  doctr?: never;
  paddleocrVl?: never;
};

export type OcrInitializeOptionsDoctr = OcrInitFolderShared & {
  initMode?: 'auto';
  modelType: 'doctr';
  ppocr?: never;
  doctr?: OcrDbDetectorOptions;
  paddleocrVl?: never;
};

export type OcrInitializeOptionsDocVlm = OcrInitFolderShared &
  OcrVlmInitFields & {
    initMode?: 'auto';
    modelType: 'doc_vlm';
    ppocr?: never;
    doctr?: never;
    paddleocrVl?: never;
  };

export type OcrInitializeOptionsNemotronParse = OcrInitFolderShared &
  OcrVlmInitFields & {
    initMode?: 'auto';
    modelType: 'nemotron_parse';
    ppocr?: never;
    doctr?: never;
    paddleocrVl?: never;
  };

export type OcrInitializeOptionsPaddleocrVl = OcrInitFolderShared &
  OcrVlmInitFields & {
    initMode?: 'auto';
    modelType: 'paddleocr_vl';
    ppocr?: never;
    doctr?: never;
    paddleocrVl?: OcrPaddleocrVlOptions;
  };

type OcrCustomInitBase = OcrInitShared & {
  initMode: 'custom';
  customConfig: OcrCustomConfig;
};

export type OcrCustomInitializeOptions =
  | (OcrCustomInitBase & {
      modelType: 'ppocr';
      ppocr?: OcrPpocrOptions;
      doctr?: never;
      paddleocrVl?: never;
    })
  | (OcrCustomInitBase & {
      modelType: 'doctr';
      ppocr?: never;
      doctr?: OcrDbDetectorOptions;
      paddleocrVl?: never;
    })
  | (OcrCustomInitBase &
      OcrVlmInitFields & {
        modelType: 'doc_vlm' | 'nemotron_parse';
        ppocr?: never;
        doctr?: never;
        paddleocrVl?: never;
      })
  | (OcrCustomInitBase &
      OcrVlmInitFields & {
        modelType: 'paddleocr_vl';
        ppocr?: never;
        doctr?: never;
        paddleocrVl?: OcrPaddleocrVlOptions;
      });

export type OcrInitializeOptions =
  | OcrInitializeOptionsAuto
  | OcrInitializeOptionsPpocr
  | OcrInitializeOptionsDoctr
  | OcrInitializeOptionsDocVlm
  | OcrInitializeOptionsNemotronParse
  | OcrInitializeOptionsPaddleocrVl
  | OcrCustomInitializeOptions;

export type OcrRecognizeOptionsBase = {
  /** Frame indices to run; default = all frames in the image buffer. */
  frames?: number[];
  /**
   * Span level filter (default `'line'`). Backends produce `line` spans;
   * `doc_vlm` titles and tables are `line` when locs exist; `block` is media
   * (picture/chart).
   */
  granularity?: TextSpatialSpanLevel;
  /**
   * Reading order for families that detect text lines (`ppocr`, `doctr`,
   * `paddleocr_vl` spotting): lines are put into columns and paragraphs from
   * their boxes. `'ltr'` (default) reads columns left to right; `'rtl'` reads
   * them right to left, also for vertical text (manga). VLM families keep the
   * model's own order.
   */
  readingDirection?: 'ltr' | 'rtl';
  /** Engine-level crop applied before family preprocessing. */
  crop?: OcrPixelRect;
  onProgress?: (progress: OcrProgress) => void;
  /**
   * Minimum ms between native progress events. Default
   * {@link OCR_PROGRESS_MIN_INTERVAL_MS} (200). `0` = unthrottled.
   * Phase / frame changes and `done === total` always emit.
   */
  progressMinIntervalMs?: number;
  /**
   * Abort at the same hooks as progress (before each Ort::Run and each
   * decode / box step). Mid-Run cancel is not supported.
   */
  signal?: AbortSignal;
};

/** Granite decode after a DocTags prefix / prompt-only reject.
 *  Default `'accepted'` stops so the SDK parser does not wait on a stream it
 *  will not use. `'full'` keeps generating through EOS / `maxNewTokens` so a
 *  custom parser can read the complete model answer on `result.raw`. */
export type OcrVlmRawMode = 'accepted' | 'full';

export type OcrRecognizeOptionsOf<F extends OcrConcreteModelType> =
  F extends OcrInstructionModelType
    ? OcrRecognizeOptionsBase & {
        instruction?: OcrInstructionOf<F>;
        raw?: OcrVlmRawMode;
      }
    : OcrRecognizeOptionsBase;

/** Untyped recognize options (union engines / JS). */
export type OcrRecognizeOptions = OcrRecognizeOptionsBase & {
  instruction?:
    | OcrDocVlmInstruction
    | OcrNemotronParseInstruction
    | OcrPaddleocrVlInstruction;
  raw?: OcrVlmRawMode;
};

/** Why a VLM greedy decode stopped. `invalid_sequence` is Granite-only: the
 *  stream left the DocTags grammar. Default `raw: 'accepted'` stops decode
 *  there; `raw: 'full'` continues so `result.raw` is the complete stream. */
export type OcrVlmStopReason =
  | 'doctag_end'
  | 'eos'
  | 'max_new_tokens'
  | 'invalid_sequence';

export type OcrStopReasonOf<F extends OcrInstructionModelType> = {
  doc_vlm: 'doctag_end' | 'eos' | 'max_new_tokens' | 'invalid_sequence';
  nemotron_parse: 'eos' | 'max_new_tokens';
  paddleocr_vl: 'eos' | 'max_new_tokens';
}[F];

export type OcrContent =
  | { format: 'markdown'; value: string }
  | { format: 'plain'; value: string }
  | { format: 'latex'; value: string }
  | { format: 'code'; value: string; language: string | null };

export type OcrElementKind =
  | 'text'
  | 'title'
  | 'sectionHeader'
  | 'listItem'
  | 'caption'
  | 'footnote'
  | 'pageHeader'
  | 'pageFooter'
  | 'formula'
  | 'code'
  | 'table'
  | 'picture'
  | 'chart'
  | 'tableOfContents'
  | 'bibliography'
  | 'checkbox'
  | 'form'
  | 'keyValueRegion';

export type OcrQuad = {
  xy: [number, number, number, number, number, number, number, number];
};

export interface OcrElement {
  kind: OcrElementKind;
  frameIndex: number;
  quad: OcrQuad | null;
  utf16Start: number | null;
  utf16End: number | null;
  headingLevel: number | null;
  checked: boolean | null;
}

type OcrVlmRecognizeShared<F extends OcrInstructionModelType> = {
  modelType: F;
  instruction: OcrInstructionOf<F>;
  spanCount: number;
  /** Decoded model stream. Present even when `content` / `elements` stay empty. */
  raw: string;
  content: OcrContent | null;
  elements: OcrElement[];
  complete: boolean;
  stopReason: OcrStopReasonOf<F>;
};

/**
 * Result of `OcrEngine.recognize`. Plain text and spans live on `textOut`.
 * Discriminated on `modelType`.
 */
export type OcrRecognizeResult =
  | { modelType: 'ppocr'; spanCount: number }
  | { modelType: 'doctr'; spanCount: number }
  | OcrVlmRecognizeShared<'doc_vlm'>
  | OcrVlmRecognizeShared<'nemotron_parse'>
  | OcrVlmRecognizeShared<'paddleocr_vl'>;

export type OcrRecognizeResultOf<F extends OcrConcreteModelType> =
  F extends OcrInstructionModelType
    ? OcrVlmRecognizeShared<F>
    : F extends 'ppocr' | 'doctr'
    ? { modelType: F; spanCount: number }
    : never;

export interface OcrEngineOf<F extends OcrConcreteModelType> {
  readonly instanceId: string;
  /**
   * The provider of the attempt that created the engine, as a bare name (`'coreml'` for
   * `'coreml:<file>'`). See `ExecutionProvider`.
   */
  readonly executionProvider: ExecutionProvider;
  /**
   * Every attempt of the create call, in order (at least one); the last one created the
   * engine. See `ProviderRequest`.
   */
  readonly providerAttempts: readonly ProviderAttempt[];
  readonly modelType: F;
  readonly capabilities: OcrCapabilitiesOf<F>;
  /**
   * Run OCR into `textOut`.
   * @throws {Error} `OCR_DESTROYED` — engine was destroyed.
   * @throws {Error} `IMAGE_INVALID_STATE` — live image buffer is still recording.
   * @throws {Error} `OCR_UNSUPPORTED_GRANULARITY` — granularity is not valid for this family.
   * @throws {Error} `OCR_INSTRUCTION_UNSUPPORTED` — instruction is not valid for this family.
   * @throws {Error} `OCR_INVALID_RECOGNIZE_SPEC` — region/spec is malformed.
   * @throws {Error} `OCR_CANCELLED` — recognize was aborted.
   * @throws {Error} `OCR_RECOGNIZE_FAILED` — native recognize failed.
   */
  recognize(
    imageBuffer: OfflineImageBufferIdSource,
    textOut: OfflineTextBufferIdSource,
    options?: OcrRecognizeOptionsOf<F>
  ): Promise<OcrRecognizeResultOf<F>>;
  destroy(): Promise<void>;
}

/** A real union so `engine.modelType === …` narrows. */
export type OcrEngine = {
  [F in OcrConcreteModelType]: OcrEngineOf<F>;
}[OcrConcreteModelType];

/** Maps `createOcr({ modelType })` onto an engine typed by model type. */
export type OcrEngineForInit<O extends OcrInitializeOptions> = O extends {
  modelType: infer T;
}
  ? T extends OcrConcreteModelType
    ? OcrEngineOf<T>
    : OcrEngine
  : OcrEngine;

export const OcrErrorCode = {
  /** A call on an engine after `destroy()`. */
  DESTROYED: 'OCR_DESTROYED',
  /** The id has no usable engine: never initialized, destroyed, or its re-init failed. */
  INSTANCE_NOT_FOUND: 'OCR_INSTANCE_NOT_FOUND',
  INVALID_ARGUMENT: 'OCR_INVALID_ARGUMENT',
  DETECT_FAILED: 'OCR_DETECT_FAILED',
  IMAGE_BUFFER_NOT_FOUND: 'OCR_IMAGE_BUFFER_NOT_FOUND',
  IMAGE_BUFFER_EMPTY: 'OCR_IMAGE_BUFFER_EMPTY',
  FRAME_READ_FAILED: 'OCR_FRAME_READ_FAILED',
  RECOGNIZE_FAILED: 'OCR_RECOGNIZE_FAILED',
  CANCELLED: 'OCR_CANCELLED',
  ALREADY_POPULATED: 'OCR_ALREADY_POPULATED',
  INTERNAL_ERROR: 'OCR_INTERNAL_ERROR',
  /** The create call failed (the last attempt was cpu); `error.userInfo.attempts` lists the attempts. */
  INIT_FAILED: 'OCR_INIT_FAILED',
  /** The process ran out of memory while loading the model; it ends the attempt list. */
  OUT_OF_MEMORY: 'OCR_OUT_OF_MEMORY',
  /** An init of the id is running, or a use of the engine did not end in time (init only; a destroy is never busy). */
  INSTANCE_BUSY: 'OCR_INSTANCE_BUSY',
  INSTRUCTION_MODEL_TYPE_MISMATCH: 'OCR_INSTRUCTION_MODEL_TYPE_MISMATCH',
  INSTRUCTION_UNSUPPORTED: 'OCR_INSTRUCTION_UNSUPPORTED',
  INVALID_REGION: 'OCR_INVALID_REGION',
  UNSUPPORTED_GRANULARITY: 'OCR_UNSUPPORTED_GRANULARITY',
  INVALID_RECOGNIZE_SPEC: 'OCR_INVALID_RECOGNIZE_SPEC',
  PARSE_UNKNOWN_KIND: 'OCR_PARSE_UNKNOWN_KIND',
  CAPABILITIES_MISMATCH: 'OCR_CAPABILITIES_MISMATCH',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'OCR_PROVIDER_FAILED',
  DESTROY_FAILED: 'OCR_DESTROY_FAILED',
} as const;

export type OcrErrorCodeValue =
  (typeof OcrErrorCode)[keyof typeof OcrErrorCode];
