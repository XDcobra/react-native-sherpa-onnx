jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    getQnnDeviceFacts: jest.fn(),
    setDebugQnnSimulation: jest.fn(),
    getDebugQnnSimulation: jest.fn(),
  },
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import {
  buildDebugQnnSimulationSpec,
  setDebugQnnSimulation,
} from '../../diagnostics/debugQnnSimulation';
import { getQnnDeviceInfo } from '../../provider';

const native = SherpaOnnx as unknown as Record<string, jest.Mock>;

describe('getQnnDeviceInfo', () => {
  it('judges the native facts', async () => {
    native.getQnnDeviceFacts!.mockResolvedValue({
      platform: 'android',
      androidApi: 34,
      socManufacturer: 'QTI',
      socModel: 'SM8750',
      soc: 'SM8750',
      htpArch: 'V79',
      isQualcomm: true,
      reason: 'ok',
      simulated: false,
    });
    expect(await getQnnDeviceInfo()).toMatchObject({
      eligible: true,
      soc: 'SM8750',
      htpArch: 'V79',
    });
  });

  it('answers a Unisoc phone as not Qualcomm', async () => {
    native.getQnnDeviceFacts!.mockResolvedValue({
      platform: 'android',
      androidApi: 33,
      socManufacturer: 'Spreadtrum',
      socModel: 'SC9863A',
      soc: null,
      htpArch: null,
      isQualcomm: false,
      reason: 'not_qualcomm',
      simulated: false,
    });
    expect(await getQnnDeviceInfo()).toMatchObject({
      eligible: false,
      reason: 'not_qualcomm',
    });
  });

  it('answers iOS as platform', async () => {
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
    expect(await getQnnDeviceInfo()).toMatchObject({
      eligible: false,
      reason: 'platform',
      androidApi: null,
    });
  });
});

describe('QNN simulation spec', () => {
  it('builds the native spec', () => {
    expect(
      buildDebugQnnSimulationSpec({
        soc: 'SM8650',
        manufacturer: 'QTI',
        api: 34,
        runtime: 'ok',
      })
    ).toBe('soc=SM8650;manufacturer=QTI;api=34;runtime=ok');
    expect(buildDebugQnnSimulationSpec({})).toBe('');
  });

  it.each(['system_library_missing', 'adsp_path_failed'] as const)(
    'passes prepare failure %s to native',
    async (runtime) => {
      native.setDebugQnnSimulation!.mockResolvedValue(true);
      await expect(setDebugQnnSimulation({ runtime })).resolves.toBe(true);
      expect(native.setDebugQnnSimulation).toHaveBeenLastCalledWith(
        `runtime=${runtime}`
      );
    }
  );

  it('rejects bad fields before the native call', async () => {
    native.setDebugQnnSimulation!.mockClear();
    await expect(setDebugQnnSimulation({ soc: 'SM;86' })).rejects.toBeTruthy();
    await expect(setDebugQnnSimulation({ api: 0 })).rejects.toBeTruthy();
    await expect(
      setDebugQnnSimulation({ runtime: 'maybe' as never })
    ).rejects.toMatchObject({
      code: 'DIAGNOSTICS_QNN_SIMULATION_INVALID_ARGUMENT',
    });
    expect(native.setDebugQnnSimulation).not.toHaveBeenCalled();
  });

  it('passes null to clear', async () => {
    native.setDebugQnnSimulation!.mockResolvedValue(true);
    await setDebugQnnSimulation(null);
    expect(native.setDebugQnnSimulation).toHaveBeenCalledWith(null);
  });
});
