import SherpaOnnx from '../../NativeSherpaOnnx';
import {
  createStreamingPunctuationConfig,
  detectPunctuationModel,
} from '../detect';

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      detect: jest.fn(async () => ({
        modelDir: '/models/punct',
        assetName: 'punct-model',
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

describe('detectPunctuationModel', () => {
  const mockSherpa = SherpaOnnx as jest.Mocked<typeof SherpaOnnx>;

  beforeEach(() => {
    jest.clearAllMocks();
  });

  it('reports the offline layout even when explicit CNN-BiLSTM detection fails', async () => {
    mockSherpa.detectPunctuationModel.mockResolvedValueOnce({
      success: false,
      isStreaming: false,
      error: 'Punctuation: cnn_bilstm layout not found',
      detectedModels: [{ type: 'ct_transformer', modelDir: '/models/punct' }],
    });

    await expect(
      createStreamingPunctuationConfig('/models/punct')
    ).rejects.toMatchObject({
      code: 'PUNCTUATION_INVALID_ARGUMENT',
      message:
        'PUNCTUATION_INVALID_ARGUMENT: model is incompatible with streaming; createStreamingPunctuation needs a streaming model',
    });
  });

  it('forwards modelType and quantization options to native', async () => {
    mockSherpa.detectPunctuationModel.mockResolvedValue({
      success: true,
      category: 'punctuation',
      selectedKind: 0,
      detectedModels: [],
      detectionSources: ['fileListing'],
      paths: { ct_transformer: '/models/punct/model.onnx' },
      quantization: 'int8',
    } as any);

    const res = await detectPunctuationModel(
      { kind: 'fs', path: '/models/punct' },
      { modelType: 'ct_transformer', quantization: 'int8' }
    );

    expect(mockSherpa.detectPunctuationModel).toHaveBeenCalledWith(
      '/models/punct',
      'punct-model',
      'ct_transformer',
      'int8'
    );
    expect(res.success).toBe(true);
    expect(res.quantization).toBe('int8');
  });
});
