import {
  digestFromHfLfs,
  mapHfSiblingsToDigests,
  resolveHuggingFaceRepoDigests,
} from '../hfDigestResolve';
import { DEFAULT_REQUEST_TIMEOUT_MS } from '../sources/fetch';

describe('hfDigestResolve', () => {
  it('prefers lfs.sha256 over oid', () => {
    expect(
      digestFromHfLfs({
        sha256: 'Aa'.repeat(32),
        oid: 'Bb'.repeat(32),
      })
    ).toBe('aa'.repeat(32));
  });

  it('falls back to lfs.oid when sha256 missing', () => {
    expect(digestFromHfLfs({ oid: 'Cc'.repeat(32) })).toBe('cc'.repeat(32));
  });

  it('maps blobs=true siblings with digests and sizes', () => {
    const map = mapHfSiblingsToDigests([
      {
        rfilename: 'model.onnx',
        size: 10,
        lfs: { sha256: 'Dd'.repeat(32), size: 99 },
      },
      {
        rfilename: 'tokens.txt',
        size: 12,
      },
    ]);

    expect(map.get('model.onnx')).toEqual({
      relativePath: 'model.onnx',
      sha256: 'dd'.repeat(32),
      bytes: 99,
    });
    expect(map.get('tokens.txt')).toEqual({
      relativePath: 'tokens.txt',
      sha256: undefined,
      bytes: 12,
    });
  });

  it('without lfs (no blobs) yields no digests', () => {
    const map = mapHfSiblingsToDigests([{ rfilename: 'model.onnx', size: 50 }]);
    expect(map.get('model.onnx')?.sha256).toBeUndefined();
    expect(map.get('model.onnx')?.bytes).toBe(50);
  });

  describe('resolveHuggingFaceRepoDigests timeouts', () => {
    const originalFetch = global.fetch;
    beforeEach(() => jest.useFakeTimers());
    afterEach(() => {
      jest.useRealTimers();
      global.fetch = originalFetch;
    });

    it('fails with NETWORK_FAILED instead of hanging (default bound)', async () => {
      global.fetch = jest.fn(
        () => new Promise<Response>(() => {})
      ) as unknown as typeof fetch;
      const p = resolveHuggingFaceRepoDigests('org/repo');
      const assertion = expect(p).rejects.toMatchObject({
        code: 'DOWNLOAD_NETWORK_FAILED',
      });
      await jest.advanceTimersByTimeAsync(DEFAULT_REQUEST_TIMEOUT_MS);
      await assertion;
    });

    it('respects requestPolicy.timeoutMs', async () => {
      global.fetch = jest.fn(
        () => new Promise<Response>(() => {})
      ) as unknown as typeof fetch;
      const p = resolveHuggingFaceRepoDigests('org/repo', {
        requestPolicy: { timeoutMs: 250 },
      });
      const assertion = expect(p).rejects.toMatchObject({
        code: 'DOWNLOAD_NETWORK_FAILED',
      });
      await jest.advanceTimersByTimeAsync(250);
      await assertion;
    });
  });
});
