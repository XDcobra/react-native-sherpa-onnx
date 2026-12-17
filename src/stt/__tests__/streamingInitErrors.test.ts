jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectSttModel: jest.fn(),
    initializeStreamingStt: jest.fn(),
  },
}));

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/stt'),
    }
  )
);

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createStreamingStt } from '../streaming';

describe('createStreamingStt init rejections', () => {
  const native = SherpaOnnx as unknown as {
    detectSttModel: jest.Mock;
    initializeStreamingStt: jest.Mock;
  };

  beforeEach(() => jest.clearAllMocks());

  it('rejects a detection failure with STT_INIT_FAILED and empty attempts', async () => {
    native.detectSttModel.mockResolvedValue({
      success: false,
      error: 'no model',
    });
    await expect(
      createStreamingStt({ modelSource: { kind: 'fs', path: '/m' } } as never)
    ).rejects.toMatchObject({
      code: 'STT_INIT_FAILED',
      userInfo: { attempts: [] },
    });
    expect(native.initializeStreamingStt).not.toHaveBeenCalled();
  });

  it.each(['whisper', 'transducer', 'zipformer_ctc', 'nemo_ctc', 'tone_ctc'])(
    'rejects a detected non-streaming %s before native initialization',
    async (modelType) => {
      native.detectSttModel.mockResolvedValue({
        success: true,
        modelType,
        isStreaming: false,
      });
      await expect(
        createStreamingStt({
          modelSource: { kind: 'fs', path: '/m' },
          modelType: 'auto',
        })
      ).rejects.toMatchObject({
        code: 'STT_INVALID_ARGUMENT',
        message:
          'STT_INVALID_ARGUMENT: model is incompatible with streaming; createStreamingStt needs a streaming model',
      });
      expect(native.initializeStreamingStt).not.toHaveBeenCalled();
    }
  );

  it('propagates a native transducer preflight rejection', async () => {
    const message =
      'model is incompatible with streaming; createStreamingStt needs a streaming model';
    native.initializeStreamingStt.mockRejectedValueOnce(
      Object.assign(new Error(message), { code: 'STT_INVALID_ARGUMENT' })
    );

    await expect(
      createStreamingStt({
        modelSource: { kind: 'fs', path: '/m' },
        modelType: 'transducer',
      })
    ).rejects.toMatchObject({ code: 'STT_INVALID_ARGUMENT', message });
  });

  it('initializes a detected streaming CTC model', async () => {
    native.detectSttModel.mockResolvedValue({
      success: true,
      modelType: 'zipformer_ctc',
      isStreaming: true,
    });
    native.initializeStreamingStt.mockResolvedValue({ success: true });

    await createStreamingStt({
      modelSource: { kind: 'fs', path: '/m' },
      modelType: 'auto',
    });

    expect(native.initializeStreamingStt).toHaveBeenCalledWith(
      expect.any(String),
      expect.objectContaining({ modelType: 'zipformer2_ctc' })
    );
  });
});
