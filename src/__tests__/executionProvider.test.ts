jest.mock('../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeAudioTagging: jest.fn(),
    destroyAudioTagging: jest.fn(),
    initializeLanguageId: jest.fn(),
    destroyLanguageId: jest.fn(),
    detectLanguageIdModel: jest.fn(async () => ({
      success: true,
      modelType: 'whisper',
      paths: { encoder: '/m/enc.onnx', decoder: '/m/dec.onnx' },
      detectedModels: [{ type: 'whisper', modelDir: '/m' }],
    })),
  },
}));

jest.mock('../detect/resolveModelInput', () =>
  require('../../test/jest/resolveFileSourceMock').createResolveFileSourceMock({
    detect: jest.fn(async () => ({ modelDir: '/m' })),
    dir: jest.fn(async (source: any) =>
      typeof source === 'string' ? source : source.path ?? '/resolved'
    ),
    files: jest.fn(async () => ({})),
  })
);

import SherpaOnnx from '../NativeSherpaOnnx';
import { executionProviderOf, providerAttemptsOf } from '../providerBridge';
import { createAudioTagging } from '../audio-tagging';
import { createLanguageId } from '../language-identification';
import { AudioTaggingErrorCode } from '../audio-tagging/types';
import { DiarizationErrorCode } from '../diarization/types';
import { EnhancementErrorCode } from '../enhancement/customConfig';
import { KwsErrorCode } from '../kws/customConfig';
import { LanguageIdErrorCode } from '../language-identification/types';
import { OcrErrorCode } from '../ocr/types';
import { PunctuationErrorCode } from '../punctuation/customConfig';
import { SeparationErrorCode } from '../separation/customConfig';
import { SpeakerEmbeddingErrorCode } from '../speaker-embedding/customConfig';
import { SttErrorCode } from '../stt/types';
import { TtsErrorCode } from '../tts/customConfig';
import { VadErrorCode } from '../vad/customConfig';
import { AlignmentErrorCode } from '../alignment/customConfig';

describe('providerAttemptsOf', () => {
  it('keeps the model of an engine of several models', () => {
    const attempts = providerAttemptsOf({
      providerAttempts: [
        {
          provider: 'nnapi',
          model: 'segmentation',
          outcome: 'failed',
          reason: 'create_failed',
          durationMs: 3,
        },
        {
          provider: 'cpu',
          model: 'segmentation',
          outcome: 'created',
          durationMs: 5,
        },
        {
          provider: 'nnapi',
          model: 'embedding',
          outcome: 'created',
          durationMs: 7,
        },
      ],
    });
    expect(attempts.map((a) => a.model)).toEqual([
      'segmentation',
      'segmentation',
      'embedding',
    ]);
    expect(attempts[0]).toEqual({
      provider: 'nnapi',
      model: 'segmentation',
      outcome: 'failed',
      reason: 'create_failed',
      durationMs: 3,
    });
  });

  it('has no model for an engine with one model', () => {
    const [a] = providerAttemptsOf({
      providerAttempts: [
        { provider: 'cpu', outcome: 'created', durationMs: 1 },
      ],
    });
    expect(a).toEqual({ provider: 'cpu', outcome: 'created', durationMs: 1 });
    expect('model' in (a as object)).toBe(false);
  });
});

describe('executionProviderOf', () => {
  it('reads the native init result', () => {
    expect(executionProviderOf({ executionProvider: 'coreml' })).toBe('coreml');
    expect(executionProviderOf({ executionProvider: 'nnapi' })).toBe('nnapi');
  });

  it("defaults to 'cpu'", () => {
    expect(executionProviderOf(undefined)).toBe('cpu');
    expect(executionProviderOf(null)).toBe('cpu');
    expect(executionProviderOf({})).toBe('cpu');
    expect(executionProviderOf({ executionProvider: '' })).toBe('cpu');
  });
});

describe('engine.executionProvider', () => {
  beforeEach(() => jest.clearAllMocks());

  it('is the provider the native init reports (after the fallback)', async () => {
    (SherpaOnnx.initializeAudioTagging as jest.Mock).mockResolvedValue({
      success: true,
      modelType: 'ced',
      executionProvider: 'cpu',
    });
    const engine = await createAudioTagging({
      modelSource: { kind: 'fs', path: '/models/ced' },
      modelType: 'ced',
      provider: 'coreml',
    } as any);
    expect(engine.executionProvider).toBe('cpu');
  });

  it('keeps the requested provider when it runs', async () => {
    (SherpaOnnx.initializeLanguageId as jest.Mock).mockResolvedValue({
      success: true,
      executionProvider: 'coreml',
    });
    const engine = await createLanguageId({
      modelSource: { kind: 'fs', path: '/models/whisper' },
      provider: 'coreml',
    } as any);
    expect(engine.executionProvider).toBe('coreml');
  });

  it("is 'cpu' when the native result has no field", async () => {
    (SherpaOnnx.initializeAudioTagging as jest.Mock).mockResolvedValue({
      success: true,
      modelType: 'ced',
    });
    const engine = await createAudioTagging({
      modelSource: { kind: 'fs', path: '/models/ced' },
      modelType: 'ced',
    } as any);
    expect(engine.executionProvider).toBe('cpu');
  });
});

describe('<MODULE>_PROVIDER_FAILED', () => {
  const tables: Array<[string, { PROVIDER_FAILED: string }, string]> = [
    ['AudioTaggingErrorCode', AudioTaggingErrorCode, 'AUDIO_TAGGING'],
    ['DiarizationErrorCode', DiarizationErrorCode, 'DIARIZATION'],
    ['EnhancementErrorCode', EnhancementErrorCode, 'ENHANCEMENT'],
    ['KwsErrorCode', KwsErrorCode, 'KWS'],
    ['LanguageIdErrorCode', LanguageIdErrorCode, 'LANGUAGE_ID'],
    ['OcrErrorCode', OcrErrorCode, 'OCR'],
    ['PunctuationErrorCode', PunctuationErrorCode, 'PUNCTUATION'],
    ['SeparationErrorCode', SeparationErrorCode, 'SEPARATION'],
    [
      'SpeakerEmbeddingErrorCode',
      SpeakerEmbeddingErrorCode,
      'SPEAKER_EMBEDDING',
    ],
    ['SttErrorCode', SttErrorCode, 'STT'],
    ['TtsErrorCode', TtsErrorCode, 'TTS'],
    ['VadErrorCode', VadErrorCode, 'VAD'],
    ['AlignmentErrorCode', AlignmentErrorCode, 'ALIGNMENT'],
  ];

  it.each(tables)(
    '%s has PROVIDER_FAILED with the module prefix',
    (_n, t, mod) => {
      expect(t.PROVIDER_FAILED).toBe(`${mod}_PROVIDER_FAILED`);
    }
  );
});
