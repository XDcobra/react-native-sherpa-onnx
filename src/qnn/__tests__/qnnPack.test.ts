import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { isQnnModelName } from '../../detect/detectModel';
import { isAssetSupportedForCategory } from '../../download/sources/github-asset-rules';
import { parseChecksumTxt } from '../../download/sources/github-common';
import { ModelCategory } from '../../download/types';
import { QNN_SOCS } from '../qnnDevice';
import { qnnPackMatchesDevice, readQnnPackInfo } from '../qnnPack';
import { evaluateQnnDevice } from '../qnnDevice';

const FIXTURES = join(__dirname, '../../../test/fixtures/qnn');

describe('readQnnPackInfo', () => {
  it('reads every field the native side states', () => {
    expect(
      readQnnPackInfo({
        socModel: 'SM8650',
        socModelId: '57',
        binaryInfo: 'ok',
        inputWindowSec: '5',
        inputFrames: '100',
        contextBinaries: '/m/encoder.bin,/m/decoder.bin',
      })
    ).toEqual({
      contextBinaries: ['/m/encoder.bin', '/m/decoder.bin'],
      socModel: 'SM8650',
      socModelId: 57,
      htpArch: 'V75',
      binaryInfo: 'ok',
      inputWindowSec: 5,
      inputFrames: 100,
    });
  });

  it('without the runtime there is no SoC and a reason', () => {
    expect(
      readQnnPackInfo({
        contextBinaries: '/m/model.bin',
        binaryInfo: 'library_missing',
      })
    ).toEqual({
      contextBinaries: ['/m/model.bin'],
      binaryInfo: 'library_missing',
    });
  });

  it('keeps an id that has no name, and ignores junk', () => {
    expect(
      readQnnPackInfo({
        contextBinaries: '/m/model.bin',
        binaryInfo: 'ok',
        socModelId: '35',
        inputWindowSec: 'abc',
        inputFrames: '-4',
        socModel: '',
      })
    ).toEqual({
      contextBinaries: ['/m/model.bin'],
      binaryInfo: 'ok',
      socModelId: 35,
    });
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

  it('is null only when the pack names no SoC or the device SoC cannot be read', () => {
    expect(qnnPackMatchesDevice({}, device('SM8650'))).toBeNull();
    const unreadable = evaluateQnnDevice({
      platform: 'android',
      androidApi: 30,
      socManufacturer: null,
      socModel: null,
      simulated: false,
    });
    expect(qnnPackMatchesDevice({ socModel: 'SM8650' }, unreadable)).toBeNull();
  });

  it('is false on a device that cannot run QNN', () => {
    expect(
      qnnPackMatchesDevice({ socModel: 'SM8650' }, device('SC9863A'))
    ).toBe(false);
    const unisoc = evaluateQnnDevice({
      platform: 'android',
      androidApi: 33,
      socManufacturer: 'Spreadtrum',
      socModel: 'SC9863A',
      simulated: false,
    });
    expect(qnnPackMatchesDevice({ socModel: 'SM8650' }, unisoc)).toBe(false);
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

describe('the SoC tables', () => {
  it('every SoC the native id map names is in QNN_SOCS, and the other way round', () => {
    const src = readFileSync(
      join(
        __dirname,
        '../../../android/src/main/cpp/jni/model_detect/stt/sherpa-onnx-qnn-binary-info.cpp'
      ),
      'utf8'
    );
    const names = [...src.matchAll(/\{\d+, "([A-Z0-9]+)"\}/g)].map(
      (m) => m[1]!
    );
    expect(names.length).toBeGreaterThan(0);
    for (const n of names) expect(Object.keys(QNN_SOCS)).toContain(n);
    expect([...names].sort()).toEqual(Object.keys(QNN_SOCS).sort());
  });
});
