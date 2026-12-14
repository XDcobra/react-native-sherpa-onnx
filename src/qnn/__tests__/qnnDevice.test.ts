import {
  QNN_SOCS,
  evaluateQnnDevice,
  normalizeQnnSoc,
  type QnnDeviceFacts,
} from '../qnnDevice';

const facts = (over: Partial<QnnDeviceFacts>): QnnDeviceFacts => ({
  platform: 'android',
  androidApi: 34,
  socManufacturer: 'QTI',
  socModel: 'SM8650',
  simulated: false,
  ...over,
});

describe('normalizeQnnSoc', () => {
  it('keeps Qualcomm part numbers and drops variant suffixes', () => {
    expect(normalizeQnnSoc('SM8650')).toBe('SM8650');
    expect(normalizeQnnSoc(' sm8550-ab ')).toBe('SM8550');
    expect(normalizeQnnSoc('SM8750P')).toBe('SM8750');
    expect(normalizeQnnSoc('QCS9100')).toBe('QCS9100');
    expect(normalizeQnnSoc('SA8295P')).toBe('SA8295');
  });
  it('rejects everything else', () => {
    for (const v of [
      'SC9863A',
      'MT6789',
      'Tensor G3',
      'exynos2400',
      '',
      'SM86',
      null,
      undefined,
    ]) {
      expect(normalizeQnnSoc(v as string | null)).toBeNull();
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

  it('knows every table SoC', () => {
    for (const [soc, arch] of Object.entries(QNN_SOCS)) {
      const d = evaluateQnnDevice(facts({ socModel: soc }));
      expect(d.eligible).toBe(true);
      expect(d.htpArch).toBe(arch);
    }
  });

  it('says not_qualcomm for other makers (Unisoc, MediaTek, Google, Samsung)', () => {
    for (const [man, model] of [
      ['Spreadtrum', 'SC9863A'],
      ['Mediatek', 'MT6789'],
      ['Google', 'Tensor G3'],
      ['Samsung', 'S5E9945'],
    ]) {
      const d = evaluateQnnDevice(
        facts({ socManufacturer: man!, socModel: model! })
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
      const d = evaluateQnnDevice(facts({ socModel: model }));
      expect(d).toMatchObject({
        eligible: false,
        reason: 'unsupported_soc',
        isQualcomm: true,
      });
    }
  });

  it('says soc_unknown when the fields are not there (Android below 12)', () => {
    const d = evaluateQnnDevice(
      facts({ androidApi: 30, socManufacturer: null, socModel: null })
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
      })
    );
    expect(d).toMatchObject({
      eligible: false,
      reason: 'platform',
      androidApi: null,
    });
  });

  it('carries the simulated flag', () => {
    expect(evaluateQnnDevice(facts({ simulated: true })).simulated).toBe(true);
  });
});
