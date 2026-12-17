jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectEnhancementModel: jest.fn(),
  },
}));

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      detect: jest.fn(async () => ({
        modelDir: '/models/enhancement',
        assetName: 'sherpa-onnx-speech-enhancement-gtcrn',
      })),
    }
  )
);

jest.mock('../../model-languages', () => ({
  publicLanguageHintsFromNative: jest.fn(() => []),
}));

jest.mock('../../model-languages/resolvePublicLanguageHints', () => ({
  ...jest.requireActual('../../model-languages/resolvePublicLanguageHints'),
  readPublicLanguageRows: jest.fn(() => []),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { detectEnhancementModel } from '../index';

describe('detectEnhancementModel', () => {
  beforeEach(() => {
    jest.clearAllMocks();
  });

  it('maps non-empty native paths.model into the result', async () => {
    (SherpaOnnx.detectEnhancementModel as jest.Mock).mockResolvedValue({
      success: true,
      isStreaming: true,
      modelType: 'gtcrn',
      detectedModels: [{ type: 'gtcrn', modelDir: '/models/enhancement' }],
      paths: { model: '/models/enhancement/gtcrn.onnx' },
    });

    const result = await detectEnhancementModel({
      kind: 'fs',
      path: '/models/enhancement',
    });

    expect(result.paths).toEqual({
      model: '/models/enhancement/gtcrn.onnx',
    });
  });

  it('omits paths when native model path is empty or whitespace', async () => {
    (SherpaOnnx.detectEnhancementModel as jest.Mock).mockResolvedValue({
      success: false,
      isStreaming: false,
      detectedModels: [],
      paths: { model: '   ' },
    });

    const result = await detectEnhancementModel({
      kind: 'fs',
      path: '/models/enhancement',
    });

    expect(result.paths).toBeUndefined();
  });

  it('maps non-empty native VoxLock paths into the result', async () => {
    (SherpaOnnx.detectEnhancementModel as jest.Mock).mockResolvedValue({
      success: true,
      isStreaming: true,
      modelType: 'voxlock',
      detectedModels: [{ type: 'voxlock', modelDir: '/models/voxlock' }],
      paths: {
        enrollModel: '/models/voxlock/voxlock_enroll.onnx',
        chunkModel: '/models/voxlock/voxlock_chunk.onnx',
      },
    });

    const result = await detectEnhancementModel({
      kind: 'fs',
      path: '/models/voxlock',
    });

    expect(result.paths).toEqual({
      enrollModel: '/models/voxlock/voxlock_enroll.onnx',
      chunkModel: '/models/voxlock/voxlock_chunk.onnx',
    });
    expect(result.modelType).toBe('voxlock');
  });

  it('forwards quantization option to native detectEnhancementModel', async () => {
    (SherpaOnnx.detectEnhancementModel as jest.Mock).mockResolvedValue({
      success: true,
      isStreaming: true,
      modelType: 'gtcrn',
      detectedModels: [],
      paths: { model: '/models/enhancement/gtcrn.int8.onnx' },
      quantization: 'int8',
    });

    const result = await detectEnhancementModel(
      { kind: 'fs', path: '/models/enhancement' },
      { quantization: 'int8' }
    );

    expect(SherpaOnnx.detectEnhancementModel).toHaveBeenCalledWith(
      '/models/enhancement',
      'sherpa-onnx-speech-enhancement-gtcrn',
      null,
      'int8'
    );
    expect(result.quantization).toBe('int8');
  });
});
