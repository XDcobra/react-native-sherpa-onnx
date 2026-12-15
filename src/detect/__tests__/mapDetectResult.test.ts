import SherpaOnnx from '../../NativeSherpaOnnx';
import { detectAudioTaggingModel } from '../../audio-tagging/detectAudioTaggingModel';
import { detectKwsModel } from '../../kws/detectKwsModel';

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAudioTaggingModel: jest.fn(),
    detectKwsModel: jest.fn(),
  },
}));

jest.mock('../../detect/resolveModelInput', () => ({
  resolveFileSource: async () => ({ modelDir: '/models' }),
}));

const model = { type: 'future-model', modelDir: '/models' };

it.each([
  {
    detect: detectKwsModel,
    native: SherpaOnnx.detectKwsModel,
    isStreaming: true,
  },
  {
    detect: detectAudioTaggingModel,
    native: SherpaOnnx.detectAudioTaggingModel,
    isStreaming: false,
  },
])(
  'validates feature detect rows (isStreaming: $isStreaming)',
  async ({ detect, native, isStreaming }) => {
    jest.mocked(native).mockResolvedValueOnce({
      success: false,
      isStreaming: true,
      error: '  missing model ',
      detectedModels: [null, { type: 'incomplete' }, { ...model, extra: true }],
      detectionSources: ['dirName', null, 'unknown'],
      quantization: ' FP16 ',
    } as unknown as Awaited<ReturnType<typeof native>>);
    await expect(
      detect({ kind: 'fs', path: '/models' })
    ).resolves.toMatchObject({
      success: false,
      isStreaming,
      error: 'missing model',
      detectedModels: [model],
      detectionSources: ['dirName'],
      quantization: 'fp16',
    });

    jest.mocked(native).mockResolvedValueOnce({
      success: true,
      isStreaming: true,
      detectedModels: { bad: 'shape' },
    } as unknown as Awaited<ReturnType<typeof native>>);
    await expect(
      detect({ kind: 'fs', path: '/models' })
    ).resolves.toMatchObject({
      success: true,
      detectedModels: [],
    });
  }
);
