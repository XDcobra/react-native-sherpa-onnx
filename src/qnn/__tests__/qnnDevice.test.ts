import {
  evaluateQnnDevice,
  isQnnDeviceReason,
  isQnnHtpArch,
  type QnnDeviceFacts,
} from '../qnnDevice';

// Native facts: `soc` and `htpArch` come from the native SoC table (ort/QnnRuntime.cpp; its
// normalization and table are covered by the C++ host test qnn_runtime_host_test).
const facts = (over: Partial<QnnDeviceFacts>): QnnDeviceFacts => ({
  platform: 'android',
  androidApi: 34,
  socManufacturer: 'QTI',
  socModel: 'SM8650',
  soc: 'SM8650',
  htpArch: 'V75',
  isQualcomm: true,
  reason: 'ok',
  simulated: false,
  ...over,
});

describe('isQnnHtpArch', () => {
  it('accepts the HTP generations and nothing else', () => {
    for (const v of ['V68', 'V69', 'V73', 'V75', 'V79', 'V81']) {
      expect(isQnnHtpArch(v)).toBe(true);
    }
    for (const v of ['V70', 'v75', '', null, undefined, 75]) {
      expect(isQnnHtpArch(v)).toBe(false);
    }
  });
});

describe('isQnnDeviceReason', () => {
  it('accepts the native reasons and nothing else', () => {
    for (const v of [
      'ok',
      'platform',
      'soc_unknown',
      'not_qualcomm',
      'unsupported_soc',
    ]) {
      expect(isQnnDeviceReason(v)).toBe(true);
    }
    for (const v of ['OK', 'unknown', '', null, undefined, 1]) {
      expect(isQnnDeviceReason(v)).toBe(false);
    }
  });
});

describe('evaluateQnnDevice', () => {
  it('accepts a known Snapdragon with its HTP generation', () => {
    const d = evaluateQnnDevice(facts({}));
    expect(d).toMatchObject({
      eligible: true,
      reason: 'ok',
      soc: 'SM8650',
      htpArch: 'V75',
      isQualcomm: true,
    });
  });

  it('takes the SoC and its HTP generation from the native facts', () => {
    const d = evaluateQnnDevice(
      facts({ socModel: 'sm8550-ab', soc: 'SM8550', htpArch: 'V73' })
    );
    expect(d).toMatchObject({
      eligible: true,
      soc: 'SM8550',
      htpArch: 'V73',
      socModel: 'sm8550-ab',
    });
  });

  it('says not_qualcomm for other makers (Unisoc, MediaTek, Google, Samsung)', () => {
    for (const [man, model] of [
      ['Spreadtrum', 'SC9863A'],
      ['Mediatek', 'MT6789'],
      ['Google', 'Tensor G3'],
      ['Samsung', 'S5E9945'],
    ]) {
      const d = evaluateQnnDevice(
        facts({
          socManufacturer: man!,
          socModel: model!,
          soc: null,
          htpArch: null,
          isQualcomm: false,
          reason: 'not_qualcomm',
        })
      );
      expect(d).toMatchObject({
        eligible: false,
        reason: 'not_qualcomm',
        soc: null,
        htpArch: null,
      });
    }
  });

  it('says unsupported_soc for a Qualcomm part outside the table', () => {
    for (const model of ['SM8150', 'SM7325', 'SM8635', 'SDM845']) {
      const d = evaluateQnnDevice(
        facts({
          socModel: model,
          soc: null,
          htpArch: null,
          reason: 'unsupported_soc',
        })
      );
      expect(d).toMatchObject({
        eligible: false,
        reason: 'unsupported_soc',
        isQualcomm: true,
      });
    }
  });

  it('says soc_unknown when the fields are not there (Android below 12)', () => {
    const d = evaluateQnnDevice(
      facts({
        androidApi: 30,
        socManufacturer: null,
        socModel: null,
        soc: null,
        htpArch: null,
        isQualcomm: false,
        reason: 'soc_unknown',
      })
    );
    expect(d).toMatchObject({ eligible: false, reason: 'soc_unknown' });
  });

  it('says platform on iOS and has no API level', () => {
    const d = evaluateQnnDevice(
      facts({
        platform: 'ios',
        androidApi: 0,
        socManufacturer: null,
        socModel: null,
        soc: null,
        htpArch: null,
        isQualcomm: false,
        reason: 'platform',
      })
    );
    expect(d).toMatchObject({
      eligible: false,
      reason: 'platform',
      androidApi: null,
    });
  });

  it('trusts the native ok and does not judge the SoC again', () => {
    const d = evaluateQnnDevice(facts({ soc: 'SM9999', htpArch: null }));
    expect(d).toMatchObject({
      eligible: true,
      reason: 'ok',
      soc: 'SM9999',
      htpArch: null,
    });
  });

  it('carries the simulated flag', () => {
    expect(evaluateQnnDevice(facts({ simulated: true })).simulated).toBe(true);
  });
});
