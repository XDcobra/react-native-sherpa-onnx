jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeStreamingEnhancement: jest.fn(),
    destroyStreamingEnhancement: jest.fn(),
    getEnhancementSampleRate: jest.fn(),
    startEnhancementPipeline: jest.fn(),
    stopStreamingPipeline: jest.fn(),
    flushStreamingPipeline: jest.fn(),
    resetStreamingPipeline: jest.fn(),
    getStreamingPipelineStatus: jest.fn(),
  },
}));

jest.mock('../../detect', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/enhancement'),
    }
  )
);

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((value: unknown) => String(value)),
}));

jest.mock('../../audiobuffer/streamingPipelineCompletion', () => ({
  createStreamingPipelineCompletionPromise: jest.fn(
    () => new Promise(() => {})
  ),
}));

jest.mock('../../segment', () => ({
  attachSegmentationEngine: jest.fn(),
  detachSegmentationEngine: jest.fn(),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import {
  attachSegmentationEngine,
  detachSegmentationEngine,
} from '../../segment';
import { createStreamingPipelineCompletionPromise } from '../../audiobuffer/streamingPipelineCompletion';
import { createStreamingEnhancement } from '../streaming';

describe('streaming enhancement continuous_frames attach', () => {
  const native = SherpaOnnx as unknown as {
    initializeStreamingEnhancement: jest.Mock;
    destroyStreamingEnhancement: jest.Mock;
    startEnhancementPipeline: jest.Mock;
    stopStreamingPipeline: jest.Mock;
  };

  beforeEach(() => {
    jest.clearAllMocks();
    native.initializeStreamingEnhancement.mockResolvedValue({
      success: true,
      frameShiftInSamples: 256,
    });
    native.destroyStreamingEnhancement.mockResolvedValue(null);
    native.startEnhancementPipeline.mockResolvedValue({
      pipelineId: 'enh_pipe_1',
    });
    native.stopStreamingPipeline.mockResolvedValue(null);
    (attachSegmentationEngine as jest.Mock).mockResolvedValue({
      engineId: 'eng_continuous_1',
    });
    (detachSegmentationEngine as jest.Mock).mockResolvedValue(undefined);
  });

  it('propagates the native model direction error', async () => {
    const message =
      'model is incompatible with streaming; createStreamingEnhancement needs a streaming model';
    native.initializeStreamingEnhancement.mockRejectedValueOnce(
      Object.assign(new Error(message), {
        code: 'ENHANCEMENT_INVALID_ARGUMENT',
      })
    );

    await expect(
      createStreamingEnhancement({
        modelSource: { kind: 'fs', path: '/models/gtcrn' },
      })
    ).rejects.toMatchObject({ code: 'ENHANCEMENT_INVALID_ARGUMENT', message });
  });

  it('attaches continuous_frames policy before starting enhancement pipeline', async () => {
    let settle!: (completion: unknown) => void;
    (
      createStreamingPipelineCompletionPromise as jest.Mock
    ).mockImplementationOnce(() => new Promise((r) => (settle = r)));
    native.stopStreamingPipeline.mockImplementationOnce(async () => {
      settle({ pipelineId: 'enh_pipe_1', reason: 'stopped' });
    });
    const enhancement = await createStreamingEnhancement({
      modelSource: { kind: 'fs', path: '/models/enhancement' },
    });

    const handle = await enhancement.enhance('live_input', 'live_output', {
      segmentation: {
        mode: 'auto',
        policy: {
          evaluator: 'continuous_frames',
          checkpointIntervalMs: 250,
        },
      },
    });

    expect(attachSegmentationEngine).toHaveBeenCalledWith('live_input', {
      policy: {
        evaluator: 'continuous_frames',
        checkpointIntervalMs: 250,
      },
    });
    expect(native.startEnhancementPipeline).toHaveBeenCalledWith(
      expect.stringMatching(/^streaming_enhancement_/),
      'live_input',
      'live_output'
    );

    await handle.stop();

    expect(native.stopStreamingPipeline).toHaveBeenCalledWith('enh_pipe_1');
    // A stop cancels: the last open segment is not committed.
    expect(detachSegmentationEngine).toHaveBeenCalledWith('eng_continuous_1', {
      flushFinal: false,
    });
  });

  it('uses continuous_frames default policy when segmentation mode is enabled without policy', async () => {
    const enhancement = await createStreamingEnhancement({
      modelSource: { kind: 'fs', path: '/models/enhancement' },
    });

    await enhancement.enhance('live_input', 'live_output', {
      segmentation: { mode: 'auto' },
    });

    expect(attachSegmentationEngine).toHaveBeenCalledWith('live_input', {
      policy: {
        evaluator: 'continuous_frames',
        checkpointIntervalMs: 1000,
      },
    });
  });

  it('rejects non-continuous streaming segmentation policies without starting native pipeline', async () => {
    const enhancement = await createStreamingEnhancement({
      modelSource: { kind: 'fs', path: '/models/enhancement' },
    });

    await expect(
      enhancement.enhance('live_input', 'live_output', {
        segmentation: {
          mode: 'auto',
          policy: { evaluator: 'speech_energy_silence' },
        },
      })
    ).rejects.toThrow('supports only continuous_frames');

    expect(attachSegmentationEngine).not.toHaveBeenCalled();
    expect(native.startEnhancementPipeline).not.toHaveBeenCalled();
  });
});
