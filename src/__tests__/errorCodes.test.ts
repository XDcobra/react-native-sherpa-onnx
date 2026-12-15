import * as fs from 'fs';
import * as path from 'path';
import { ImageErrorCode } from '../imagebuffer/types';
import { PdfErrorCode } from '../pdf/types';
import { DocumentErrorCode } from '../document/types';
import { ReaderErrorCode, callNative } from '../reader/api';
import { DecodeErrorCode } from '../audiobuffer/types';
import { VideoPreviewErrorCode } from '../videopreview/types';
import { FileIOErrorCode } from '../fileio/types';
import { PipelineAudioErrorCode } from '../audiobuffer/types';
import { LanguageIdErrorCode } from '../language-identification/types';
import { AudioSaveErrorCode } from '../audio/types';
import { AudioTaggingErrorCode } from '../audio-tagging/types';
import { DiarizationErrorCode } from '../diarization/types';
import { SttErrorCode } from '../stt/types';
import { OcrErrorCode } from '../ocr/types';
import { PipelineTextErrorCode } from '../textbuffer/types';
import { PipelineSegmentErrorCode } from '../segmentbuffer/types';
import { SpeakerEmbeddingErrorCode } from '../speaker-embedding/customConfig';
import { EnhancementErrorCode } from '../enhancement/customConfig';
import { TtsErrorCode } from '../tts/customConfig';
import { PunctuationErrorCode } from '../punctuation/customConfig';
import { AlignmentErrorCode } from '../alignment/customConfig';
import { SeparationErrorCode } from '../separation/customConfig';
import { KwsErrorCode } from '../kws/customConfig';
import { VadErrorCode } from '../vad/customConfig';

/** Error codes are `<MODULE>_<WHAT>`; internal failures `<MODULE>_INTERNAL_ERROR`. */
describe('error code families', () => {
  const families: Array<[string, Record<string, string>, string]> = [
    ['ImageErrorCode', ImageErrorCode, 'IMAGE_'],
    ['PdfErrorCode', PdfErrorCode, 'PDF_'],
    ['DocumentErrorCode', DocumentErrorCode, 'DOCUMENT_'],
    ['ReaderErrorCode', ReaderErrorCode, 'READER_'],
    ['DecodeErrorCode', DecodeErrorCode, 'DECODE_'],
  ];

  it.each(families)(
    '%s values carry the module prefix and match their keys',
    (_name, codes, prefix) => {
      for (const [key, value] of Object.entries(codes)) {
        expect(value).toBe(`${prefix}${key}`);
      }
    }
  );

  it('names internal failures INTERNAL_ERROR', () => {
    expect(ImageErrorCode.INTERNAL_ERROR).toBe('IMAGE_INTERNAL_ERROR');
    expect(PdfErrorCode.INTERNAL_ERROR).toBe('PDF_INTERNAL_ERROR');
    expect(VideoPreviewErrorCode.VIDEO_COMPOSE_INTERNAL_ERROR).toBe(
      'VIDEO_COMPOSE_INTERNAL_ERROR'
    );
    expect(DecodeErrorCode.FAILED).toBe('DECODE_FAILED');
  });

  it('maps a native reader rejection onto error.code', async () => {
    await expect(
      callNative(() =>
        Promise.reject(
          Object.assign(new Error('no reading structure'), {
            code: 'READER_NO_STRUCTURE',
          })
        )
      )
    ).rejects.toMatchObject({ code: 'READER_NO_STRUCTURE' });
  });
});

describe('no code outside the rule in the sources', () => {
  const root = path.resolve(__dirname, '../..');
  const dirs = ['src', 'android/src/main', 'ios'];
  const exts = /\.(ts|tsx|kt|java|mm|m|h|cpp|cc)$/;
  const files: string[] = [];
  const walk = (dir: string) => {
    if (!fs.existsSync(dir)) return;
    for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
      const p = path.join(dir, e.name);
      if (e.isDirectory()) {
        if (e.name === '__tests__' || e.name === 'include') continue;
        walk(p);
      } else if (exts.test(e.name)) {
        files.push(p);
      }
    }
  };
  for (const d of dirs) walk(path.join(root, d));

  const banned = [
    /\bERR_(IMAGE|PDF|DOC|READER)_/,
    /["'`@]VIDEO_(COMPOSE_)?INTERNAL["'`]/,
    /["'`]SEGMENT_INTERNAL["'`]/,
    /DECODE_DECODE_ERROR/,
    /["'](POLICY_INVALID|POLICY_INVALID_FOR_OFFLINE|POLICY_MODEL_UNAVAILABLE|POLICY_PUNCTUATION_INSTANCE_NOT_FOUND|BUFFER_STATE_INVALID|ENGINE_ALREADY_ATTACHED|ENGINE_DETACHED)["']/,
    /"(INVALID_ARGUMENT|MODEL_LOAD_FAILED|NOT_INITIALIZED)"/,
  ];

  it('finds the source files', () => {
    expect(files.length).toBeGreaterThan(100);
  });

  it('has no old code literal', () => {
    const hits: string[] = [];
    for (const f of files) {
      const lines = fs.readFileSync(f, 'utf8').split('\n');
      lines.forEach((line, i) => {
        for (const re of banned) {
          if (re.test(line)) {
            hits.push(`${path.relative(root, f)}:${i + 1}: ${line.trim()}`);
          }
        }
      });
    }
    expect(hits).toEqual([]);
  });
});

/**
 * X-17: every code is `<MODULE>_<WHAT>`; an operation that failed is `…_FAILED`;
 * `_ERROR` ends only `<MODULE>_INTERNAL_ERROR`.
 */
describe('module prefix and suffix rule (X-17)', () => {
  const root = path.resolve(__dirname, '../..');
  const dirs = ['src', 'android/src/main', 'ios', 'example/src'];
  const exts = /\.(ts|tsx|kt|java|mm|m|h|cpp|cc)$/;
  const skip = ['__tests__', 'include', 'node_modules', 'vendor'];
  const files: string[] = [];
  const walk = (dir: string) => {
    if (!fs.existsSync(dir)) return;
    for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
      const p = path.join(dir, e.name);
      if (e.isDirectory()) {
        if (skip.includes(e.name)) continue;
        walk(p);
      } else if (exts.test(e.name)) {
        files.push(p);
      }
    }
  };
  for (const d of dirs) walk(path.join(root, d));
  const scan = (re: RegExp): string[] => {
    const hits: string[] = [];
    for (const f of files) {
      const lines = fs.readFileSync(f, 'utf8').split('\n');
      lines.forEach((line, i) => {
        for (const m of line.matchAll(re)) {
          hits.push(`${path.relative(root, f)}:${i + 1}: ${m[1]}`);
        }
      });
    }
    return hits;
  };
  const codeOf = (hit: string) => hit.slice(hit.lastIndexOf(' ') + 1);

  const oldCodes = [
    'ALIGNMENT_CONSTRAINED_ACCURATE_ERROR|ALIGNMENT_ERROR|ARCHIVE_ERROR',
    'ASSET_READ_ERROR|AUDIO_CAPTURE_ERROR|AUDIO_FILE_READ_ERROR',
    'AUDIO_FILE_WRITE_ERROR|AUDIO_SAVE_ENCODE_ERROR|AUDIO_SAVE_FILE_WRITE_ERROR',
    'AUDIO_SESSION_CONFIG_ERROR|AUDIO_SESSION_ROUTE_ERROR|AUDIO_SESSION_STATE_ERROR',
    'AUDIO_SPOOL_ERROR|AUDIO_SPOOL_NOT_AVAILABLE|AUDIO_TAGGING_DETECT_ERROR',
    'AUDIO_TAGGING_INIT_ERROR|AUDIO_TAGGING_OFFLINE_OOM|BPE_VOCAB_REQUIRED',
    'BUFFER_INVALIDATED|CHECKSUM_ERROR|CHECKSUM_FAILED',
    'CHECKSUM_MISMATCH|COREML_SUPPORT_ERROR|DECODE_RESAMPLE_ERROR',
    'DETECT_ERROR|DIAGNOSTIC_ERROR|DIARIZATION_DETECT_ERROR',
    'DIARIZATION_EMBEDDING_ERROR|DIARIZATION_ERROR|DIARIZATION_INFERENCE_ERROR',
    'DIARIZATION_INIT_ERROR|DIARIZATION_METADATA_ERROR|DIARIZATION_MODEL_LOAD_ERROR',
    'DOWNLOAD_CANCEL_ERROR|DOWNLOAD_PAUSE_ERROR|DOWNLOAD_RESUME_ERROR',
    'DOWNLOAD_START_ERROR|ENCODE_JNI_ERROR|ENHANCEMENT_ERROR',
    'ENHANCEMENT_INIT_ERROR|ENHANCEMENT_PIPELINE_BUFFER_KIND_MISMATCH|ENHANCEMENT_PIPELINE_BUFFER_NOT_FOUND',
    'ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING|ENHANCEMENT_PIPELINE_SAMPLE_RATE_MISMATCH|ENHANCE_INVALID_ARGUMENT',
    'FILEIO_READ_ERROR|FILEIO_RESOLVE_ERROR|FILEIO_WRITE_ERROR',
    'HOTWORDS_NOT_SUPPORTED|INFERENCE_FAILED|INIT_ERROR',
    'INSUFFICIENT_DISK_SPACE|INVALID_ARGS|INVALID_HOTWORDS_FILE',
    'INVALID_MODELING_UNIT|INVALID_URL|JSI_NOT_INSTALLED',
    'KWS_DETECT_ERROR|KWS_PIPELINE_AUDIO_BUFFER_NOT_FOUND|KWS_PIPELINE_BUFFER_KIND_MISMATCH',
    'KWS_PIPELINE_BUFFER_NOT_RECORDING|KWS_PIPELINE_SAMPLE_RATE_MISMATCH|KWS_PIPELINE_TEXT_BUFFER_NOT_FOUND',
    'LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND|LANGUAGE_ID_DETECT_ERROR|LANGUAGE_ID_INIT_ERROR',
    'LIST_ASSETS_ERROR|LIST_MODELS_ERROR|LIVE_OFFLINE_SEGMENTATION_REQUIRED',
    'MISSING_FILES|NNAPI_SUPPORT_ERROR|OFFLINE_OOM',
    'ONLINE_ENHANCEMENT_ERROR|ONLINE_ENHANCEMENT_INIT_ERROR|ORCHESTRATION_CONSUMER_ERROR',
    'PAD_NETWORK_ERROR|PAD_REMOVE_ERROR|PATH_REQUIRED',
    'PATH_RESOLVE_ERROR|PCM_PLAYER_ERROR|PIPELINE_ERROR',
    'PIPELINE_FLUSH_ERROR|PIPELINE_RESET_ERROR|PROVIDERS_ERROR',
    'PUNCTUATION_ERROR|PUNCTUATION_INIT_ERROR|PUNCTUATION_ORCHESTRATION_ERROR',
    'PUNCTUATION_PIPELINE_ERROR|PUNCT_DETECT_ERROR|QNN_SUPPORT_ERROR',
    'SEPARATION_DETECT_ERROR|SEPARATION_ERROR|SEPARATION_INIT_ERROR',
    'SID_ENROLLMENT_BUNDLE_INVALID|SID_ENROLLMENT_DIM_MISMATCH|SID_ENROLLMENT_MODEL_MISMATCH',
    'SID_ENROLL_INVALID_RESULT|SID_INSTANCE_NOT_FOUND|SID_INVALID_ARGUMENT',
    'SID_INVALID_OPTIONS|SID_LABEL_FAILED|SID_MANAGER_NOT_FOUND',
    'SID_PIPELINE_AUDIO_BUFFER_NOT_FOUND|SID_PIPELINE_SEGMENT_BUFFER_NOT_FOUND|SPEAKER_EMBEDDING_COMPUTE_ERROR',
    'SPEAKER_EMBEDDING_DETECT_ERROR|SPEAKER_EMBEDDING_INIT_ERROR|SPEAKER_EMBEDDING_MANAGER_ERROR',
    'SPEAKER_IDENTIFICATION_PIPELINE_AUDIO_BUFFER_NOT_FOUND|SPEAKER_IDENTIFICATION_PIPELINE_SEGMENT_BUFFER_NOT_FOUND|STREAMING_PIPELINE_ERROR',
    'STT_MODEL_DETECTION_FAILED|STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND|STT_PIPELINE_BUFFER_KIND_MISMATCH',
    'STT_PIPELINE_BUFFER_NOT_RECORDING|STT_PIPELINE_SAMPLE_RATE_MISMATCH|STT_PIPELINE_SEGMENT_BUFFER_NOT_FOUND',
    'STT_PIPELINE_TEXT_BUFFER_NOT_FOUND|TEST_ERROR|TRANSFER_CURSORS_ACTIVE',
    'TRANSFER_INVALID_STATE|TRANSFER_SPOOL_UNAVAILABLE|TTS_CLEANUP_ERROR',
    'TTS_ERROR|TTS_GENERATE_ERROR|TTS_INIT_ERROR',
    'TTS_OFFLINE_LIVE_PIPELINE_ERROR|TTS_PIPELINE_AUDIO_BUFFER_NOT_FOUND|TTS_PIPELINE_BUFFER_NOT_RECORDING',
    'TTS_PIPELINE_SAMPLE_RATE_MISMATCH|TTS_PIPELINE_TEXT_BUFFER_NOT_FOUND|TTS_RELEASE_ERROR',
    'TTS_UPDATE_ERROR|VAD_MODEL_INIT_FAILED|VALIDATE_ERROR',
    'VIDEO_PREVIEW_RELEASED|VISUALIZATION_INTERNAL_ERROR|VISUALIZATION_INVALID_INPUT',
    'VISUALIZATION_INVALID_OPTIONS|XNNPACK_SUPPORT_ERROR',
    'AUDIO_ALREADY_FINALIZED|ALIGNMENT_AUDIO_BUFFER_EMPTY|ALIGNMENT_AUDIO_BUFFER_KIND_MISMATCH',
    'ALIGNMENT_AUDIO_BUFFER_NOT_FOUND|ALIGNMENT_TEXT_BUFFER_EMPTY|ALIGNMENT_TEXT_BUFFER_KIND_MISMATCH',
    'ALIGNMENT_TEXT_BUFFER_NOT_FOUND|TTS_AUDIO_OUT_KIND_MISMATCH|TTS_AUDIO_OUT_NOT_FOUND',
    'TTS_OUTPUT_SAMPLE_RATE_MISMATCH|TTS_REFERENCE_AUDIO_BUFFER_NOT_FOUND|TTS_TEXT_BUFFER_KIND_MISMATCH',
    'TTS_TEXT_BUFFER_NOT_FOUND|TTS_REFERENCE_AUDIO_BUFFER_KIND_MISMATCH|TTS_TEXT_BUFFER_EMPTY',
  ]
    .join('|')
    .split('|');

  it('has no old code literal', () => {
    const re = new RegExp(
      `["'\`@\\[](${oldCodes.join('|')})(?![A-Z0-9_])`,
      'g'
    );
    expect(scan(re)).toEqual([]);
  });

  it('names a failed teardown _DESTROY_FAILED on every platform', () => {
    expect(
      scan(/["'`@]([A-Z][A-Z0-9_]*_CLEANUP_FAILED)(?![A-Z0-9_])/g)
    ).toEqual([]);
  });

  // Upper-case literals that end in _ERROR but are not error codes.
  const notCodes = new Set<string>([]);

  it('ends a code in _ERROR only for <MODULE>_INTERNAL_ERROR', () => {
    const re = /["'`@]([A-Z][A-Z0-9]*(?:_[A-Z0-9]+)*_ERROR)(?=["'`:\]\s])/g;
    const hits = scan(re).filter((h) => {
      const code = codeOf(h);
      return !code.endsWith('_INTERNAL_ERROR') && !notCodes.has(code);
    });
    expect(hits).toEqual([]);
  });

  const modules = [
    'ALIGNMENT',
    'ASSETS',
    'AUDIO',
    'CODEC',
    'DECODE',
    'DETECT',
    'DIAGNOSTICS',
    'DIARIZATION',
    'DOCUMENT',
    'DOWNLOAD',
    'ENCODE',
    'ENHANCEMENT',
    'FILEIO',
    'IMAGE',
    'KWS',
    'LANGUAGE_ID',
    'OCR',
    'ODR',
    'ORCHESTRATION',
    'PAD',
    'PCM_PLAYER',
    'PDF',
    'PIPELINE',
    'PROBE',
    'PROVIDER',
    'PUNCTUATION',
    'READER',
    'SEGMENT',
    'SEGMENTATION',
    'SEPARATION',
    'SPEAKER_EMBEDDING',
    'SPEAKER_IDENTIFICATION',
    'STT',
    'TEST',
    'TEXT',
    'TTS',
    'VAD',
    'VIDEO',
  ];

  // Alignment linker warning kinds (`LinkerWarningCode`): result warnings, never `error.code`.
  const warningKinds = new Set([
    'LOW_CONFIDENCE_UNIT',
    'ANCHOR_HYP_MISMATCH',
    'HYP_TIMESTAMP_GAP',
    'PARTIAL_COVERAGE',
  ]);

  it('raises only codes with a module prefix', () => {
    const re =
      /(?:reject\(\s*@?"|sdkError\(\s*'|code: ')([A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+)["']/g;
    const hits = scan(re).filter(
      (h) =>
        !warningKinds.has(codeOf(h)) &&
        !modules.some((m) => codeOf(h).startsWith(`${m}_`))
    );
    expect(hits).toEqual([]);
  });
});

describe('error code objects follow the rule (X-17)', () => {
  const objects: Array<[string, Record<string, string>]> = [
    ['FileIOErrorCode', FileIOErrorCode],
    ['PipelineAudioErrorCode', PipelineAudioErrorCode],
    ['LanguageIdErrorCode', LanguageIdErrorCode],
    ['AudioSaveErrorCode', AudioSaveErrorCode],
    ['AudioTaggingErrorCode', AudioTaggingErrorCode],
    ['DiarizationErrorCode', DiarizationErrorCode],
    ['SttErrorCode', SttErrorCode],
    ['OcrErrorCode', OcrErrorCode],
    ['PipelineTextErrorCode', PipelineTextErrorCode],
    ['PipelineSegmentErrorCode', PipelineSegmentErrorCode],
    ['SpeakerEmbeddingErrorCode', SpeakerEmbeddingErrorCode],
  ];

  it.each(objects)(
    '%s: each value ends with its key, keys follow the suffix rule',
    (_name, codes) => {
      for (const [key, value] of Object.entries(codes)) {
        expect(`${key} -> ${value}`).toMatch(/ -> [A-Z]+_[A-Z0-9_]+$/);
        expect(value.endsWith(key)).toBe(true);
        if (key.endsWith('_ERROR')) expect(key).toBe('INTERNAL_ERROR');
      }
    }
  );

  it('PipelineAudioErrorCode values carry AUDIO_', () => {
    for (const value of Object.values(PipelineAudioErrorCode)) {
      expect(value.startsWith('AUDIO_')).toBe(true);
    }
  });
});

describe('destroyed objects reject with <MODULE>_DESTROYED (X-17)', () => {
  const root = path.resolve(__dirname, '..');
  const files: string[] = [];
  const walk = (dir: string) => {
    for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
      const p = path.join(dir, e.name);
      if (e.isDirectory()) {
        if (e.name !== '__tests__') walk(p);
      } else if (/\.tsx?$/.test(e.name)) {
        files.push(p);
      }
    }
  };
  walk(root);

  it('no plain Error for a destroyed object', () => {
    const hits = files
      .filter((f) =>
        /new Error\(\s*`[^`]*has been destroyed/.test(
          fs.readFileSync(f, 'utf8')
        )
      )
      .map((f) => path.relative(root, f));
    expect(hits).toEqual([]);
  });

  it('every destroyed code is <MODULE>_DESTROYED', () => {
    const codes = new Set<string>();
    for (const f of files) {
      const src = fs.readFileSync(f, 'utf8');
      for (const m of src.matchAll(/['"`]([A-Z][A-Z0-9_]*_DESTROYED)['"`]/g)) {
        codes.add(m[1]!);
      }
    }
    expect([...codes].filter((c) => c.endsWith('_ENGINE_DESTROYED'))).toEqual(
      []
    );
  });
});

/**
 * L5: every engine module has the three create-time codes of the provider rework in its
 * `ErrorCode` table (`INIT_FAILED`, `OUT_OF_MEMORY`, `PROVIDER_FAILED`), and a table entry
 * is named after its module. Alignment has no `INIT_FAILED`: its session is built inside the
 * alignment call, whose failures keep their own codes.
 */
describe('provider error codes of every engine module (L5)', () => {
  const tables: Array<[string, Record<string, string>, string]> = [
    ['Stt', SttErrorCode, 'STT'],
    ['Tts', TtsErrorCode, 'TTS'],
    ['Vad', VadErrorCode, 'VAD'],
    ['Kws', KwsErrorCode, 'KWS'],
    ['Enhancement', EnhancementErrorCode, 'ENHANCEMENT'],
    ['Separation', SeparationErrorCode, 'SEPARATION'],
    ['Diarization', DiarizationErrorCode, 'DIARIZATION'],
    ['Alignment', AlignmentErrorCode, 'ALIGNMENT'],
    ['Ocr', OcrErrorCode, 'OCR'],
    ['Punctuation', PunctuationErrorCode, 'PUNCTUATION'],
    ['LanguageId', LanguageIdErrorCode, 'LANGUAGE_ID'],
    ['AudioTagging', AudioTaggingErrorCode, 'AUDIO_TAGGING'],
    ['SpeakerEmbedding', SpeakerEmbeddingErrorCode, 'SPEAKER_EMBEDDING'],
  ];

  it.each(tables)(
    '%sErrorCode has the create-time codes',
    (_n, codes, prefix) => {
      expect((codes as Record<string, string>).PROVIDER_FAILED).toBe(
        `${prefix}_PROVIDER_FAILED`
      );
      expect((codes as Record<string, string>).OUT_OF_MEMORY).toBe(
        `${prefix}_OUT_OF_MEMORY`
      );
      if (prefix !== 'ALIGNMENT') {
        expect((codes as Record<string, string>).INIT_FAILED).toBe(
          `${prefix}_INIT_FAILED`
        );
      }
    }
  );
});

describe('no *_INVALID_OPTIONS code beside INVALID_ARGUMENT', () => {
  const walk = (dir: string): string[] =>
    fs
      .readdirSync(dir, { withFileTypes: true })
      .flatMap((e) =>
        e.isDirectory()
          ? walk(path.join(dir, e.name))
          : /\.tsx?$/.test(e.name)
          ? [path.join(dir, e.name)]
          : []
      );

  it.each(['vad', 'speaker-identification', 'visualization'])(
    '%s reports invalid options as INVALID_ARGUMENT',
    (dir) => {
      const offenders = walk(path.join(__dirname, '..', dir)).filter((f) =>
        fs.readFileSync(f, 'utf8').includes('INVALID_OPTIONS')
      );
      expect(offenders).toEqual([]);
    }
  );
});
