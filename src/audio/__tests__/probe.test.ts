jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: { probeAudioFileDuration: jest.fn() },
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { probeAudioFileDuration } from '../probe';

const mockProbe = SherpaOnnx.probeAudioFileDuration as jest.Mock;

describe('probeAudioFileDuration in µs', () => {
  it('returns durationUs as native computed it from the frames', async () => {
    mockProbe.mockResolvedValue({ durationUs: 1_000_062, isExact: true });
    await expect(
      probeAudioFileDuration({ kind: 'fs', path: '/tmp/a.wav' })
    ).resolves.toEqual({ durationUs: 1_000_062, isExact: true });
  });

  it('returns null for a native result without durationUs', async () => {
    mockProbe.mockResolvedValue({ durationMs: 1000, isExact: true });
    await expect(
      probeAudioFileDuration({ kind: 'fs', path: '/tmp/a.wav' })
    ).resolves.toBeNull();
  });
});
