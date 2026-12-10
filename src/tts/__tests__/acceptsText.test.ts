jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeTts: jest.fn(),
    destroyTts: jest.fn(async () => {}),
  },
}));

jest.mock('../../detect', () => ({
  resolveFileSourceForModelInit: jest.fn(async () => '/models/tts'),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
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

  it('warns once at init when no lexicon was passed', async () => {
    mockInit.mockResolvedValue(initResult({ acceptsText: false }));
    const warn = jest.spyOn(console, 'warn').mockImplementation(() => {});
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });
    expect(warn).toHaveBeenCalledTimes(1);
    expect(String(warn.mock.calls[0]?.[0])).toContain('TTS_LEXICON_MISSING');
    await tts.destroy();
    warn.mockRestore();
  });

  it('rejects plain text with TTS_LEXICON_MISSING before touching native', async () => {
    mockInit.mockResolvedValue(initResult({ acceptsText: false }));
    jest.spyOn(console, 'warn').mockImplementation(() => {});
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
});
