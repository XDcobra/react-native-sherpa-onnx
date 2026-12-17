jest.mock('../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeAudioTagging: jest.fn(),
    destroyAudioTagging: jest.fn(),
    initializeStreamingDiarization: jest.fn(),
  },
}));

jest.mock('../detect/resolveModelInput', () =>
  require('../../test/jest/resolveFileSourceMock').createResolveFileSourceMock({
    detect: jest.fn(async () => ({ modelDir: '/m' })),
    dir: jest.fn(async (source: any) =>
      typeof source === 'string' ? source : source.path ?? '/resolved'
    ),
    files: jest.fn(async () => ({})),
  })
);

import SherpaOnnx from '../NativeSherpaOnnx';
import { ProviderErrorCode } from '../errors/commonErrorCodes';
import {
  encodeProviderRequest,
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../providerBridge';
import { createAudioTagging } from '../audio-tagging';
import { sdkRunError } from '../sdkError';
import { providerUserInfoOf } from '../alignment/providerFailure';
import { pipelineFailureError } from '../audiobuffer/streamingPipelineControl';

describe('encodeProviderRequest', () => {
  it("defaults to 'cpu'", () => {
    expect(encodeProviderRequest(undefined)).toBe('cpu');
  });

  it('a string is one entry', () => {
    expect(encodeProviderRequest('xnnpack')).toBe('xnnpack');
    expect(encodeProviderRequest(' coreml:/a/b.cfg ')).toBe('coreml:/a/b.cfg');
  });

  it('a list keeps its order and adds nothing', () => {
    expect(encodeProviderRequest(['coreml:/a/b.cfg', 'coreml', 'cpu'])).toBe(
      'coreml:/a/b.cfg\ncoreml\ncpu'
    );
    expect(encodeProviderRequest(['nnapi'])).toBe('nnapi');
  });

  it('turns a file URI into the plain path, in a string and in a list', () => {
    expect(encodeProviderRequest('coreml:file:///data/app/ml%20x.cfg')).toBe(
      'coreml:/data/app/ml x.cfg'
    );
    expect(
      encodeProviderRequest(['nnapi:FILE://localhost/a/b.cfg', 'coreml', 'cpu'])
    ).toBe('nnapi:/a/b.cfg\ncoreml\ncpu');
    // a plain path, a name without a file and a bad escape stay as they are
    expect(encodeProviderRequest('xnnpack:/a/b.cfg')).toBe('xnnpack:/a/b.cfg');
    expect(encodeProviderRequest('cpu')).toBe('cpu');
    expect(encodeProviderRequest('coreml:file:///a/%zz.cfg')).toBe(
      'coreml:/a/%zz.cfg'
    );
  });

  it('decodes %2F as a path separator and stays one entry', () => {
    expect(encodeProviderRequest('coreml:file:///a%2Fb.cfg')).toBe(
      'coreml:/a/b.cfg'
    );
  });

  it.each([
    ['%0A', 'coreml:file:///a%0Acpu'],
    ['%0a', 'coreml:file:///a%0acpu'],
    ['%0D', 'coreml:file:///a%0Dcpu'],
    ['%00', 'nnapi:file:///x.cfg%00junk'],
    ['%09', 'nnapi:file://localhost/x%09.cfg'],
    ['%7F', 'xnnpack:file:///x%7F.cfg'],
  ])('rejects a file URI that decodes to a control character (%s)', (_n, v) => {
    expect(() => encodeProviderRequest(v)).toThrow(
      expect.objectContaining({ code: 'PROVIDER_INVALID_REQUEST' })
    );
    expect(() => encodeProviderRequest(['cpu', v])).toThrow(
      expect.objectContaining({ code: 'PROVIDER_INVALID_REQUEST' })
    );
  });

  it.each([
    ['an empty string', ''],
    ['a blank string', '  '],
    ['an empty list', []],
    ['a list with an empty entry', ['cpu', '']],
    ['an entry with a newline', ['cpu\ncoreml']],
    ['a non-string entry', [1 as unknown as string]],
    ['a number', 3 as unknown as string],
  ])('rejects %s', (_name, value) => {
    expect(() => encodeProviderRequest(value as any)).toThrow(
      expect.objectContaining({ code: ProviderErrorCode.INVALID_REQUEST })
    );
  });
});

describe('providerAttemptsOf', () => {
  it('reads the native attempts and keeps their order', () => {
    expect(
      providerAttemptsOf({
        providerAttempts: [
          {
            provider: 'nnapi',
            outcome: 'unavailable',
            reason: 'os_version',
            message: 'NNAPI needs Android API level 27 or later',
            durationMs: 0,
          },
          { provider: 'cpu', outcome: 'created', durationMs: 12 },
        ],
      })
    ).toEqual([
      {
        provider: 'nnapi',
        outcome: 'unavailable',
        reason: 'os_version',
        message: 'NNAPI needs Android API level 27 or later',
        durationMs: 0,
      },
      { provider: 'cpu', outcome: 'created', durationMs: 12 },
    ]);
  });

  it('is empty without usable data', () => {
    expect(providerAttemptsOf(undefined)).toEqual([]);
    expect(providerAttemptsOf({})).toEqual([]);
    expect(providerAttemptsOf({ providerAttempts: 'x' })).toEqual([]);
    expect(
      providerAttemptsOf({ providerAttempts: [null, 3, { provider: 1 }] })
    ).toEqual([]);
  });

  it('drops empty reason and message', () => {
    const [a] = providerAttemptsOf({
      providerAttempts: [
        { provider: 'cpu', outcome: 'created', reason: '', message: '' },
      ],
    });
    expect(a).toEqual({ provider: 'cpu', outcome: 'created', durationMs: 0 });
  });

  it('executionProviderOf stays the bare name of the created attempt', () => {
    expect(executionProviderOf({ executionProvider: 'coreml' })).toBe('coreml');
  });
});

describe('create* passes the request through', () => {
  beforeEach(() => jest.clearAllMocks());

  it('encodes a list for the native bridge and reports the attempts', async () => {
    (SherpaOnnx.initializeAudioTagging as jest.Mock).mockResolvedValue({
      success: true,
      modelType: 'ced',
      executionProvider: 'cpu',
      providerAttempts: [
        {
          provider: 'xnnpack',
          outcome: 'failed',
          reason: 'create_failed',
          message: 'boom',
          durationMs: 4,
        },
        { provider: 'cpu', outcome: 'created', durationMs: 9 },
      ],
    });
    const engine = await createAudioTagging({
      modelSource: { kind: 'fs', path: '/models/ced' },
      modelType: 'ced',
      provider: ['xnnpack', 'cpu'],
    } as any);
    const call = (SherpaOnnx.initializeAudioTagging as jest.Mock).mock
      .calls[0]!;
    expect(call[1].provider).toBe('xnnpack\ncpu');
    expect(engine.executionProvider).toBe('cpu');
    expect(engine.providerAttempts.map((a) => a.outcome)).toEqual([
      'failed',
      'created',
    ]);
  });

  it('leaves the default to native when no provider is given', async () => {
    (SherpaOnnx.initializeAudioTagging as jest.Mock).mockResolvedValue({
      success: true,
      modelType: 'ced',
    });
    const engine = await createAudioTagging({
      modelSource: { kind: 'fs', path: '/models/ced' },
      modelType: 'ced',
    } as any);
    const call = (SherpaOnnx.initializeAudioTagging as jest.Mock).mock
      .calls[0]!;
    expect(call[1].provider).toBeUndefined();
    expect(engine.providerAttempts).toEqual([]);
  });

  it('rejects an invalid request before any native call', async () => {
    await expect(
      createAudioTagging({
        modelSource: { kind: 'fs', path: '/models/ced' },
        modelType: 'ced',
        provider: [],
      } as any)
    ).rejects.toMatchObject({ code: ProviderErrorCode.INVALID_REQUEST });
    expect(SherpaOnnx.initializeAudioTagging).not.toHaveBeenCalled();
  });
});

describe('sdkInitError', () => {
  it('always carries attempts, empty without a report', () => {
    expect(sdkInitError('TTS_INIT_FAILED', 'x').userInfo).toEqual({
      attempts: [],
    });
    expect(sdkInitError('TTS_INIT_FAILED', 'x', {}).userInfo).toEqual({
      attempts: [],
    });
  });

  it('lists the attempts of the result and names provider and phase of a provider failure', () => {
    const raw = {
      providerAttempts: [
        { provider: 'coreml', outcome: 'failed', durationMs: 1 },
        { provider: 'xnnpack', outcome: 'failed', durationMs: 2 },
      ],
    };
    expect(
      sdkInitError('TTS_INIT_FAILED', 'x', raw).userInfo?.attempts
    ).toHaveLength(2);
    const failed = sdkInitError('TTS_PROVIDER_FAILED', 'x', raw);
    expect(failed.userInfo).toMatchObject({
      provider: 'xnnpack',
      phase: 'init',
    });
    expect(sdkInitError('TTS_PROVIDER_FAILED', 'x').userInfo).toMatchObject({
      provider: 'unknown',
      phase: 'init',
      attempts: [],
    });
  });

  it('carries the model facts of the pre-check (QNN pack) as attempt reasons', () => {
    const raw = {
      providerAttempts: [
        {
          provider: 'qnn',
          outcome: 'unavailable',
          reason: 'model_mismatch',
          message: 'QNN context binaries for SM8650; this device is SM8750',
          durationMs: 0,
        },
        {
          provider: 'cpu',
          outcome: 'unavailable',
          reason: 'model_mismatch',
          durationMs: 0,
        },
      ],
    };
    const err = sdkInitError('STT_INIT_FAILED', 'x', raw);
    expect(err.code).toBe('STT_INIT_FAILED');
    expect(err.userInfo?.attempts?.map((a) => a.reason)).toEqual([
      'model_mismatch',
      'model_mismatch',
    ]);
    const missing = sdkInitError('STT_PROVIDER_FAILED', 'x', {
      providerAttempts: [
        {
          provider: 'qnn',
          outcome: 'unavailable',
          reason: 'runtime_missing',
          durationMs: 0,
        },
      ],
    });
    expect(missing.userInfo).toMatchObject({
      provider: 'qnn',
      phase: 'init',
      attempts: [{ reason: 'runtime_missing' }],
    });
  });
});

describe('error mapping', () => {
  it('a run failure carries provider and phase run', () => {
    const err = sdkRunError('STT_PROVIDER_FAILED', 'boom', 'coreml');
    expect(err.userInfo).toEqual({ provider: 'coreml', phase: 'run' });
  });

  it('other codes carry no userInfo', () => {
    expect(
      sdkRunError('STT_FAILED', 'boom', 'coreml').userInfo
    ).toBeUndefined();
  });

  it('a failed pipeline reports phase run', () => {
    const err = pipelineFailureError({
      pipelineId: 'p1',
      state: 'failed',
      error: 'STT_PROVIDER_FAILED: boom (execution provider nnapi)',
      errorCode: 'STT_PROVIDER_FAILED',
      errorProvider: 'nnapi',
    } as any) as any;
    expect(err.code).toBe('STT_PROVIDER_FAILED');
    expect(err.userInfo).toEqual({ provider: 'nnapi', phase: 'run' });
  });

  it('an out-of-memory pipeline keeps its code and has no provider info', () => {
    const err = pipelineFailureError({
      pipelineId: 'p1',
      state: 'failed',
      error: 'STT_OUT_OF_MEMORY: no memory (execution provider nnapi)',
      errorCode: 'STT_OUT_OF_MEMORY',
    } as any) as any;
    expect(err.code).toBe('STT_OUT_OF_MEMORY');
    expect(err.userInfo).toBeUndefined();
  });

  it('alignment names the provider of a failed call and its phase run', () => {
    expect(providerUserInfoOf({ userInfo: { provider: 'xnnpack' } })).toEqual({
      provider: 'xnnpack',
      phase: 'run',
    });
    // The text is never read: without a provider from native it is unknown.
    expect(providerUserInfoOf({})).toEqual({
      provider: 'unknown',
      phase: 'run',
    });
  });
});
