import SherpaOnnx from '../NativeSherpaOnnx';
import { runOfflineAudioPipeline } from '../pipeline/offlineOrchestrator';
import type { AudioToAudioOrchestrationResult } from '../pipeline/offlineOrchestrator';
import type {
  OfflineAudioBufferIdSource,
  OfflineAudioBufferRef,
} from '../audiobuffer/types';
import { validateSegmentationConfig } from '../segment/validation';
import type { EnhanceOptions } from './types';
import { DEFAULT_SPEECH_SEGMENTATION_POLICY } from '../segment/defaultPolicies';

export async function runOfflineEnhancementPipeline(
  input: OfflineAudioBufferIdSource,
  instanceId: string,
  options: EnhanceOptions = {}
): Promise<AudioToAudioOrchestrationResult<OfflineAudioBufferRef>> {
  const segmentation = validateSegmentationConfig({
    mode: options.segmentation?.mode,
    policy: options.segmentation?.policy,
    featureName: 'offline enhancement',
    domain: 'speech',
    supportsManual: false,
    defaultPolicy: DEFAULT_SPEECH_SEGMENTATION_POLICY,
  });

  return runOfflineAudioPipeline(
    input,
    async (segIn, segOut) => {
      await SherpaOnnx.enhanceOfflineAudioBuffers(
        instanceId,
        segIn.bufferId,
        segOut.bufferId
      );
    },
    {
      segmentation,
      errorRecovery: options.errorRecovery,
      maxRetriesPerSegment: options.maxRetriesPerSegment,
      retryExhaustedFallback: options.retryExhaustedFallback,
      onProgress: options.onProgress,
      overlapSamples: options.overlapSamples,
      preserveTiming: options.preserveTiming,
      signal: options.signal,
    }
  );
}
