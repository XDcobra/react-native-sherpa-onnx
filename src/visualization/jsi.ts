import { requireJsi } from '../audiobuffer/jsi';
import { sdkError } from '../sdkError';

export function takeVisualizationFrames(transferId: string): ArrayBuffer {
  const id = transferId.trim();
  if (!id) {
    throw sdkError(
      'AUDIO_VISUALIZATION_INVALID_TRANSFER_ID',
      'transferId must be a non-empty string'
    );
  }

  const jsi = requireJsi() as {
    takeVisualizationFrames?: (value: string) => ArrayBuffer;
  };

  if (typeof jsi.takeVisualizationFrames !== 'function') {
    throw sdkError(
      'AUDIO_JSI_NOT_INSTALLED',
      'takeVisualizationFrames is not available in SherpaOnnx JSI'
    );
  }

  return jsi.takeVisualizationFrames(id);
}
