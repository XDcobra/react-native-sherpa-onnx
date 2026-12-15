jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeTts: jest.fn(),
    destroyTts: jest.fn(async () => {}),
  },
}));

jest.mock('../../textbuffer', () => ({
  ...jest.requireActual('../../textbuffer'),
  getPipelineTextBufferInfo: jest.fn(async () => ({
    kind: 'offlineTextBuffer',
    utf16Length: 5,
  })),
}));

jest.mock('../../detect', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/tts'),
    }
  )
);

import SherpaOnnx from '../../NativeSherpaOnnx';
import { getPipelineTextBufferInfo } from '../../textbuffer';
import { createTts } from '../index';

const mockInit = SherpaOnnx.initializeTts as jest.Mock;

function initResult(extra: Record<string, unknown>) {
  return {
    success: true,
    detectedModels: [{ type: 'vits', modelDir: '/models/tts' }],
    sampleRate: 22050,
    numSpeakers: 1,
    ...extra,
  };
}

const OFFLINE_TEXT_ID = 'txt_off_12345678-1234-1234-1234-123456789abc';
const LIVE_TEXT_ID = 'txt_live_12345678-1234-1234-1234-123456789abc';

let warnSpy: jest.SpyInstance;

beforeEach(() => {
  // The dev warning is expected for models without a text frontend.
  warnSpy = jest.spyOn(console, 'warn').mockImplementation(() => {});
});

afterEach(() => {
  warnSpy.mockRestore();
});

describe('createTts acceptsText', () => {
  beforeEach(() => mockInit.mockReset());

  it('is false when the engine reports no text frontend, and init still succeeds', async () => {
    mockInit.mockResolvedValue(initResult({ acceptsText: false }));
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });
    expect(tts.acceptsText).toBe(false);
    await tts.destroy();
  });

  it('is true when the engine reports a text frontend', async () => {
    mockInit.mockResolvedValue(initResult({ acceptsText: true }));
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });
    expect(tts.acceptsText).toBe(true);
    await tts.destroy();
  });

  it('is true when an older native build does not report it', async () => {
    mockInit.mockResolvedValue(initResult({}));
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });
    expect(tts.acceptsText).toBe(true);
    await tts.destroy();
  });
});

describe('createTts without a text frontend', () => {
  beforeEach(() => mockInit.mockReset());

  it('warns once per model folder at init (dev only)', async () => {
    mockInit.mockResolvedValue(
      initResult({
        acceptsText: false,
        detectedModels: [{ type: 'vits', modelDir: '/models/warn-once' }],
      })
    );
    const first = await createTts({
      modelSource: { kind: 'fs', path: '/models/warn-once' },
    });
    const second = await createTts({
      modelSource: { kind: 'fs', path: '/models/warn-once' },
    });
    expect(warnSpy).toHaveBeenCalledTimes(1);
    expect(String(warnSpy.mock.calls[0]?.[0])).toContain('TTS_LEXICON_MISSING');
    await first.destroy();
    await second.destroy();
  });

  it('rejects plain text with TTS_LEXICON_MISSING before touching native', async () => {
    mockInit.mockResolvedValue(initResult({ acceptsText: false }));
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });
    await expect(
      tts.synthesize(
        { bufferId: 't' } as never,
        { bufferId: 'a' } as never,
        undefined
      )
    ).rejects.toMatchObject({ code: 'TTS_LEXICON_MISSING' });
    await tts.destroy();
  });

  it('rejects the live overload up front with TTS_LEXICON_MISSING', async () => {
    mockInit.mockResolvedValue(initResult({ acceptsText: false }));
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });
    await expect(
      tts.synthesize(
        LIVE_TEXT_ID as never,
        'live_1' as never,
        {
          segmentation: { mode: 'auto' },
        } as never
      )
    ).rejects.toMatchObject({ code: 'TTS_LEXICON_MISSING' });
    await tts.destroy();
  });

  it('leaves an empty text to the native TTS_EMPTY_TEXT', async () => {
    mockInit.mockResolvedValue(initResult({ acceptsText: false }));
    (getPipelineTextBufferInfo as jest.Mock).mockResolvedValue({
      kind: 'offlineTextBuffer',
      utf16Length: 0,
    });
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });
    // Past the up-front check the call goes on (and fails later in the mock), not with LEXICON_MISSING.
    await expect(
      tts.synthesize(
        OFFLINE_TEXT_ID as never,
        { bufferId: 'a' } as never,
        undefined
      )
    ).rejects.not.toMatchObject({ code: 'TTS_LEXICON_MISSING' });
    await tts.destroy();
  });
});
