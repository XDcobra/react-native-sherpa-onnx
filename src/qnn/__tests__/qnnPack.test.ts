import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { isQnnModelName } from '../../detect/detectModel';
import { isAssetSupportedForCategory } from '../../download/sources/github-asset-rules';
import { parseChecksumTxt } from '../../download/sources/github-common';
import { ModelCategory } from '../../download/types';
import { qnnPackMatchesDevice, readQnnPackInfo } from '../qnnPack';
import { evaluateQnnDevice } from '../qnnDevice';

const FIXTURES = join(__dirname, '../../../test/fixtures/qnn');

describe('readQnnPackInfo', () => {
  it('reads every field the native side states', () => {
    expect(
      readQnnPackInfo({
        socModel: 'SM8650',
        htpArch: 'V75',
        inputWindowSec: '5',
        inputFrames: '100',
        contextBinaries: '/m/encoder.bin,/m/decoder.bin',
      })
    ).toEqual({
      contextBinaries: ['/m/encoder.bin', '/m/decoder.bin'],
      socModel: 'SM8650',
      htpArch: 'V75',
      inputWindowSec: 5,
      inputFrames: 100,
    });
  });

  it('leaves out what is not stated and ignores junk', () => {
    expect(readQnnPackInfo({ contextBinaries: '/m/model.bin' })).toEqual({
      contextBinaries: ['/m/model.bin'],
    });
    expect(
      readQnnPackInfo({
        contextBinaries: '/m/model.bin',
        inputWindowSec: 'abc',
        inputFrames: '-4',
        socModel: '',
      })
    ).toEqual({ contextBinaries: ['/m/model.bin'] });
    expect(readQnnPackInfo({ socModel: 'SM8650' })).toBeUndefined();
    expect(readQnnPackInfo(undefined)).toBeUndefined();
    expect(readQnnPackInfo('x')).toBeUndefined();
  });
});

describe('qnnPackMatchesDevice', () => {
  const device = (socModel: string | null) =>
    evaluateQnnDevice({
      platform: 'android',
      androidApi: 34,
      socManufacturer: 'QTI',
      socModel,
      simulated: false,
    });

  it('compares the pack SoC with the device SoC', () => {
    expect(qnnPackMatchesDevice({ socModel: 'SM8650' }, device('SM8650'))).toBe(
      true
    );
    expect(qnnPackMatchesDevice({ socModel: 'SM8450' }, device('SM8650'))).toBe(
      false
    );
  });

  it('is null when either side is unknown', () => {
    expect(qnnPackMatchesDevice({}, device('SM8650'))).toBeNull();
    expect(
      qnnPackMatchesDevice({ socModel: 'SM8650' }, device('SC9863A'))
    ).toBeNull();
  });
});

describe('QNN catalog naming', () => {
  const styles = [
    'sherpa-onnx-qnn-SM8650-binary-10-seconds-paraformer-zh-2023-03-28-int8.tar.bz2',
    'sherpa-onnx-qnn-SM8650-binary-parakeet-ctc-0.6b-10s.tar.bz2',
    'sherpa-onnx-qnn-SM8650-binary-reazonspeech-zipformer-transducer-ja-10s-2024-08-01.tar.bz2',
    'sherpa-onnx-qnn-SM8750-binary-x-asr-streaming-zipformer-transducer-zh-en-2026-06-05-chunk-size-160ms.tar.bz2',
    'sherpa-onnx-qnn-SM8650-binary-whisper-tiny.tar.bz2',
    'sherpa-onnx-qnn-SM8650-binary-moonshine-tiny-en-5s.tar.bz2',
    'sherpa-onnx-qnn-SM8650-binary-nemotron-speech-streaming-en-0.6b-160ms.tar.bz2',
  ];

  it('lists every upstream binary naming style, with or without a window', () => {
    for (const name of styles) {
      expect(
        isAssetSupportedForCategory(ModelCategory.Qnn, name, 'tar.bz2')
      ).toBe(true);
      expect(isQnnModelName(name)).toBe(true);
    }
  });

  it('does not list model-library or runtime-library releases', () => {
    for (const name of [
      'sherpa-onnx-qnn-moonshine-base-10s-android-aarch64.tar.bz2',
      'qnn-libs-2.40.0.251030.tar.bz2',
    ]) {
      expect(
        isAssetSupportedForCategory(ModelCategory.Qnn, name, 'tar.bz2')
      ).toBe(false);
    }
  });
});

describe('QNN checksum.txt', () => {
  it('parses the upstream tab-separated format', () => {
    const text = readFileSync(join(FIXTURES, 'checksum-sample.txt'), 'utf8');
    const map = parseChecksumTxt(text);
    expect(map.size).toBe(4);
    expect(
      map.get(
        'sherpa-onnx-qnn-QCS9100-binary-1-seconds-zipformer-ctc-zh-2025-07-03-int8.tar.bz2'
      )
    ).toMatch(/^[0-9a-f]{64}$/);
  });
});
