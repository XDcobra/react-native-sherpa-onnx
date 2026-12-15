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
    const r = await prepareQnnRuntime({ libDir: '/data/qnn' });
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
    expect(await prepareQnnRuntime({ libDir: '/data/qnn' })).toMatchObject({
      ok: false,
      reason: 'platform',
    });
    expect(native.prepareQnnRuntime).not.toHaveBeenCalled();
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
    expect(native.prepareQnnRuntime).toHaveBeenCalledWith('/data/skel', null);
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
    expect(native.prepareQnnRuntime).toHaveBeenCalledWith(null, null);
    expect(r).toMatchObject({
      ok: false,
      reason: 'library_missing',
      backendLoaded: false,
    });
  });

  it('passes the runtime directory separately from an optional Skel override', async () => {
    native.prepareQnnRuntime!.mockResolvedValue({
      ok: true,
      reason: 'ok',
      backendLoaded: true,
      systemLoaded: true,
      adspLibraryPath: '/data/qnn;/dsp',
    });
    const r = await prepareQnnRuntime({ libDir: ' /data/qnn ' });
    expect(native.prepareQnnRuntime).toHaveBeenCalledWith(null, '/data/qnn');
    expect(r.adspLibraryPath).toBe('/data/qnn;/dsp');
    await prepareQnnRuntime({ libDir: '/data/qnn', skelDir: ' /data/dsp ' });
    expect(native.prepareQnnRuntime).toHaveBeenLastCalledWith(
      '/data/dsp',
      '/data/qnn'
    );
  });

  it('preserves a native rejection when a library set is already loaded', async () => {
    native.prepareQnnRuntime!.mockRejectedValueOnce({
      code: 'PROVIDER_INVALID_REQUEST',
    });
    await expect(prepareQnnRuntime({ libDir: '/other' })).rejects.toMatchObject(
      {
        code: 'PROVIDER_INVALID_REQUEST',
      }
    );
  });

  it.each(['libDir', 'skelDir'])(
    'rejects invalid %s before device lookup',
    async (key) => {
      for (const value of [
        '',
        '  ',
        'rel/dir',
        '/a;/b',
        '/a\n/b',
        '/a\r',
        '/a\0/b',
        '/a/../b',
        '/a/.. ',
        5,
        null,
      ]) {
        await expect(prepareQnnRuntime({ [key]: value })).rejects.toMatchObject(
          {
            code: 'PROVIDER_INVALID_REQUEST',
          }
        );
      }
      expect(native.getQnnDeviceFacts).not.toHaveBeenCalled();
      expect(native.prepareQnnRuntime).not.toHaveBeenCalled();
    }
  );

  it('marks a simulated answer', async () => {
    native.probeQnnRuntime!.mockResolvedValue({
      ok: true,
      reason: 'ok',
      simulated: true,
    });
    expect((await probeQnnRuntime()).simulated).toBe(true);
  });
});
