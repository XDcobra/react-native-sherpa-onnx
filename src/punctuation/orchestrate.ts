import SherpaOnnx from '../NativeSherpaOnnx';
import { runOfflineTextPipeline } from '../pipeline/offlineOrchestrator';
import type { OrchestrationResult } from '../pipeline/offlineOrchestrator';
import type {
  OfflineTextBufferIdSource,
  OfflineTextBufferRef,
} from '../textbuffer/types';
import { validateSegmentationConfig } from '../segment/validation';
import type { PunctuateOptions } from './types';
import { resolveTextInputNormalization } from './textInputNormalization';
import { DEFAULT_SHORT_TEXT_SEGMENTATION_POLICY } from '../segment/defaultPolicies';

export async function runPunctuationPipeline(
  input: OfflineTextBufferIdSource,
  instanceId: string,
  options: PunctuateOptions = {}
): Promise<OrchestrationResult<OfflineTextBufferRef>> {
  const segmentation = validateSegmentationConfig({
    mode: options.segmentation?.mode,
    policy: options.segmentation?.policy,
    featureName: 'offline punctuation',
    domain: 'text',
    supportsManual: false,
    defaultPolicy: DEFAULT_SHORT_TEXT_SEGMENTATION_POLICY,
  });

  const textInputNormalization = resolveTextInputNormalization(
    'offline',
    options.textInputNormalization
  );

  return runOfflineTextPipeline(
    input,
    async (segIn, segOut) => {
      await SherpaOnnx.punctuateOfflineTextBuffers(
        instanceId,
        segIn.bufferId,
        segOut.bufferId,
        textInputNormalization
      );
    },
    {
      segmentation,
      errorRecovery: options.errorRecovery,
      maxRetriesPerSegment: options.maxRetriesPerSegment,
      retryExhaustedFallback: options.retryExhaustedFallback,
      onProgress: options.onProgress,
      overlapChars: options.overlapChars,
      textSkipPlaceholder: options.textSkipPlaceholder,
      linkMap: options.linkMap,
      signal: options.signal,
    }
  );
}
