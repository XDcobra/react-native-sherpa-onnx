jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    getQnnDeviceFacts: jest.fn(),
    prepareQnnRuntime: jest.fn(),
    probeQnnRuntime: jest.fn(),
  },
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { prepareQnnRuntime, probeQnnRuntime } from '../../provider';

const native = SherpaOnnx as unknown as Record<string, jest.Mock>;

const snapdragon = {
  platform: 'android',
  androidApi: 34,
  socManufacturer: 'QTI',
  socModel: 'SM8650',
  soc: 'SM8650',
  htpArch: 'V75',
  isQualcomm: true,
  reason: 'ok',
  simulated: false,
};
const unisoc = {
  platform: 'android',
  androidApi: 33,
  socManufacturer: 'Spreadtrum',
  socModel: 'SC9863A',
  soc: null,
  htpArch: null,
  isQualcomm: false,
  reason: 'not_qualcomm',
  simulated: false,
};

beforeEach(() => {
  jest.clearAllMocks();
});

describe('a native reason this SDK does not know', () => {
  it('is an error, not a device', async () => {
    native.getQnnDeviceFacts!.mockResolvedValue({
      ...snapdragon,
      reason: 'brand_new_reason',
    });
    await expect(probeQnnRuntime()).rejects.toMatchObject({
      code: 'PROVIDER_QNN_DEVICE_INFO_FAILED',
    });
    expect(native.probeQnnRuntime).not.toHaveBeenCalled();
  });
});

describe('on a device that is not an eligible Qualcomm phone', () => {
  it('probe answers the device reason and loads nothing', async () => {
    native.getQnnDeviceFacts!.mockResolvedValue(unisoc);
    const r = await probeQnnRuntime();
    expect(r).toMatchObject({ ok: false, reason: 'not_qualcomm' });
    expect(r.message).toMatch(/not available/);
    expect(native.probeQnnRuntime).not.toHaveBeenCalled();
  });

  it('prepare is a no-op with a clear status', async () => {
    native.getQnnDeviceFacts!.mockResolvedValue(unisoc);
    const r = await prepareQnnRuntime({ skelDir: '/data/skel' });
    expect(r).toMatchObject({
      ok: false,
      reason: 'not_qualcomm',
      adspLibraryPath: null,
      backendLoaded: false,
      systemLoaded: false,
    });
    expect(native.prepareQnnRuntime).not.toHaveBeenCalled();
  });

  it('answers platform on iOS', async () => {
    native.getQnnDeviceFacts!.mockResolvedValue({
      platform: 'ios',
      androidApi: 0,
      socManufacturer: null,
      socModel: null,
      soc: null,
      htpArch: null,
      isQualcomm: false,
      reason: 'platform',
      simulated: false,
    });
    expect(await probeQnnRuntime()).toMatchObject({ reason: 'platform' });
  });
});

describe('on an eligible Snapdragon', () => {
  beforeEach(() => native.getQnnDeviceFacts!.mockResolvedValue(snapdragon));

  it('probe passes the native answer through', async () => {
    native.probeQnnRuntime!.mockResolvedValue({
      ok: true,
      reason: 'ok',
      buildId: 'v2.43.1',
      simulated: false,
    });
    expect(await probeQnnRuntime()).toEqual({
      ok: true,
      reason: 'ok',
      buildId: 'v2.43.1',
      simulated: false,
    });
  });

  it.each([
    'library_missing',
    'symbol_missing',
    'no_provider',
    'backend_create_failed',
    'device_create_failed',
  ])('probe reports %s', async (reason) => {
    native.probeQnnRuntime!.mockResolvedValue({
      ok: false,
      reason,
      message: 'detail',
      simulated: false,
    });
    expect(await probeQnnRuntime()).toMatchObject({
      ok: false,
      reason,
      message: 'detail',
    });
  });

  it('prepare passes the skel directory and reports the path', async () => {
    native.prepareQnnRuntime!.mockResolvedValue({
      ok: true,
      reason: 'ok',
      adspLibraryPath: '/data/skel;/dsp',
      backendLoaded: true,
      systemLoaded: true,
      simulated: false,
    });
    const r = await prepareQnnRuntime({ skelDir: ' /data/skel ' });
    expect(native.prepareQnnRuntime).toHaveBeenCalledWith('/data/skel');
    expect(r).toMatchObject({
      ok: true,
      adspLibraryPath: '/data/skel;/dsp',
      backendLoaded: true,
    });
  });

  it('prepare without options passes null', async () => {
    native.prepareQnnRuntime!.mockResolvedValue({
      ok: false,
      reason: 'library_missing',
      simulated: false,
    });
    const r = await prepareQnnRuntime();
    expect(native.prepareQnnRuntime).toHaveBeenCalledWith(null);
    expect(r).toMatchObject({
      ok: false,
      reason: 'library_missing',
      backendLoaded: false,
    });
  });

  it('prepare refuses a bad skel directory before any native call', async () => {
    for (const skelDir of ['rel/dir', '/a;/b', '/a\n/b', 5 as never]) {
      await expect(prepareQnnRuntime({ skelDir })).rejects.toMatchObject({
        code: 'PROVIDER_INVALID_REQUEST',
      });
    }
    expect(native.prepareQnnRuntime).not.toHaveBeenCalled();
  });

  it('marks a simulated answer', async () => {
    native.probeQnnRuntime!.mockResolvedValue({
      ok: true,
      reason: 'ok',
      simulated: true,
    });
    expect((await probeQnnRuntime()).simulated).toBe(true);
  });
});
