jest.mock('../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    getQnnSupport: jest.fn(),
    getNnapiSupport: jest.fn(),
    getXnnpackSupport: jest.fn(),
    getCoreMlSupport: jest.fn(),
  },
}));

import SherpaOnnx from '../NativeSherpaOnnx';
import {
  getCoreMlSupport,
  getNnapiSupport,
  getQnnSupport,
  getXnnpackSupport,
} from '../provider';
import { ProviderErrorCode } from '../errors/commonErrorCodes';

const native = SherpaOnnx as unknown as Record<string, jest.Mock>;

const probes = [
  ['qnn', 'getQnnSupport', getQnnSupport],
  ['nnapi', 'getNnapiSupport', getNnapiSupport],
  ['xnnpack', 'getXnnpackSupport', getXnnpackSupport],
  ['coreml', 'getCoreMlSupport', getCoreMlSupport],
] as const;

describe.each(probes)('%s probe', (name, nativeName, probe) => {
  beforeEach(() => {
    native[nativeName]!.mockReset();
    native[nativeName]!.mockResolvedValue({
      providerCompiled: true,
      hasAccelerator: false,
      canInit: false,
      reason: 'no_nodes',
      message: 'took none',
    });
  });

  it('passes the model and no entry by default', async () => {
    const result = await probe();
    expect(native[nativeName]).toHaveBeenCalledWith(undefined, undefined);
    expect(result).toEqual({
      providerCompiled: true,
      hasAccelerator: false,
      canInit: false,
      reason: 'no_nodes',
      message: 'took none',
    });
  });

  it('passes modelBase64 through', async () => {
    await probe('AAAA');
    expect(native[nativeName]).toHaveBeenCalledWith('AAAA', undefined);
  });

  it('takes the same <name>:<file> entries as engines', async () => {
    await probe(undefined, ` ${name}:/data/probe.config `);
    expect(native[nativeName]).toHaveBeenCalledWith(
      undefined,
      `${name}:/data/probe.config`
    );
    await probe(undefined, name.toUpperCase());
    expect(native[nativeName]).toHaveBeenLastCalledWith(
      undefined,
      name.toUpperCase()
    );
  });

  it('rejects an entry that names another provider', async () => {
    const other = 'cpu';
    await expect(probe(undefined, `${other}:/x`)).rejects.toMatchObject({
      code: ProviderErrorCode.INVALID_REQUEST,
    });
    expect(native[nativeName]).not.toHaveBeenCalled();
  });

  it('rejects an empty or multi-line entry', async () => {
    await expect(probe(undefined, '  ')).rejects.toMatchObject({
      code: ProviderErrorCode.INVALID_REQUEST,
    });
    await expect(probe(undefined, `${name}\n${name}`)).rejects.toMatchObject({
      code: ProviderErrorCode.INVALID_REQUEST,
    });
    expect(native[nativeName]).not.toHaveBeenCalled();
  });

  it('passes a native rejection on', async () => {
    native[nativeName]!.mockRejectedValue(
      Object.assign(new Error('boom'), { code: 'PROVIDER_X_PROBE_FAILED' })
    );
    await expect(probe()).rejects.toMatchObject({
      code: 'PROVIDER_X_PROBE_FAILED',
    });
  });
});
