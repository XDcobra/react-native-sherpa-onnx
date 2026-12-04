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
