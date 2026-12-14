import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { isQnnModelName } from '../../detect/detectModel';
import { isAssetSupportedForCategory } from '../../download/sources/github-asset-rules';
import { parseChecksumTxt } from '../../download/sources/github-common';
import { ModelCategory } from '../../download/types';
import { qnnPackMatchesDevice, readQnnPackInfo } from '../qnnPack';
import { evaluateQnnDevice, isQnnHtpArch } from '../qnnDevice';

const FIXTURES = join(__dirname, '../../../test/fixtures/qnn');

describe('readQnnPackInfo', () => {
  it('reads every field the native side states', () => {
    expect(
      readQnnPackInfo({
        socModel: 'SM8650',
        htpArch: 'V75',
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

  it('reads the streaming chunk of a streaming pack', () => {
    expect(
      readQnnPackInfo({
        contextBinaries: '/m/encoder.bin,/m/decoder.bin,/m/joiner.bin',
        binaryInfo: 'library_missing',
        streaming: 'true',
        chunkMs: '160',
      })
    ).toEqual({
      contextBinaries: ['/m/encoder.bin', '/m/decoder.bin', '/m/joiner.bin'],
      binaryInfo: 'library_missing',
      streaming: true,
      chunkMs: 160,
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
  // `soc` as the native table names it (SC9863A is no Qualcomm SoC, so it has none).
  const device = (socModel: string | null) =>
    evaluateQnnDevice({
      platform: 'android',
      androidApi: 34,
      socManufacturer: 'QTI',
      socModel,
      soc: socModel === 'SM8650' ? 'SM8650' : null,
      htpArch: socModel === 'SM8650' ? 'V75' : null,
      isQualcomm: true,
      reason: socModel === 'SM8650' ? 'ok' : 'unsupported_soc',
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
      soc: null,
      htpArch: null,
      isQualcomm: false,
      reason: 'soc_unknown',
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
      soc: null,
      htpArch: null,
      isQualcomm: false,
      reason: 'not_qualcomm',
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

describe('the SoC table', () => {
  it('is defined once, natively, and its HTP generations are the ones the type names', () => {
    const cpp = (rel: string) =>
      readFileSync(
        join(__dirname, '../../../android/src/main/cpp', rel),
        'utf8'
      );
    const runtime = cpp('ort/QnnRuntime.cpp');
    const rows = [
      ...runtime.matchAll(/\{"([A-Z0-9]+)", (\d+), "(V\d+)"\}/g),
    ].map((m) => ({ name: m[1]!, id: Number(m[2]), arch: m[3]! }));
    expect(rows.length).toBeGreaterThan(0);
    expect(new Set(rows.map((r) => r.name)).size).toBe(rows.length);
    expect(new Set(rows.map((r) => r.id)).size).toBe(rows.length);
    for (const r of rows) expect(isQnnHtpArch(r.arch)).toBe(true);
    // No second table in the binary-info reader.
    const reader = cpp('jni/model_detect/stt/sherpa-onnx-qnn-binary-info.cpp');
    expect(reader).not.toMatch(/\{\d+, "SM\d{4}"\}/);
  });
});
