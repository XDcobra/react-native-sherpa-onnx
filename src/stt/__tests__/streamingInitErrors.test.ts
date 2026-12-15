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

  it('rejects a detected offline type with STT_INIT_FAILED and empty attempts', async () => {
    native.detectSttModel.mockResolvedValue({
      success: true,
      modelType: 'whisper',
    });
    await expect(
      createStreamingStt({ modelSource: { kind: 'fs', path: '/m' } } as never)
    ).rejects.toMatchObject({
      code: 'STT_INIT_FAILED',
      userInfo: { attempts: [] },
    });
  });
});
