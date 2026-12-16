import { readFileSync } from 'fs';
import { join } from 'path';
import { parseQnnReleaseName, qnnReleaseMatchesDevice } from '../qnnRelease';

const fixture = readFileSync(
  join(__dirname, '../../licensing/__tests__/fixtures/qnn-binary-assets.txt'),
  'utf8'
);

describe('QNN release names', () => {
  it('derives the SoC and window for every captured upstream asset', () => {
    let count = 0;
    let windowlessStreaming = 0;
    const senseVoiceWindows = new Set<number>();
    for (const line of fixture.trim().split('\n')) {
      const name = line.split('\t')[1]!;
      const parts = name.slice(0, -'.tar.bz2'.length).split('-');
      const body = parts.slice(5);
      const streaming = body.includes('streaming');
      let windowSec: number | undefined;
      if (body[1] === 'seconds') {
        windowSec = Number(body[0]);
        body.splice(0, 2);
      } else {
        const windowIndex = body.findIndex((part) => /^\d+s$/.test(part));
        if (windowIndex !== -1) {
          windowSec = Number(body[windowIndex]!.slice(0, -1));
          body.splice(windowIndex, 1);
        }
      }
      const release = parseQnnReleaseName(name);
      expect(release).toEqual({
        soc: parts[3],
        stem: body.join('-'),
        streaming,
        ...(windowSec === undefined ? {} : { windowSec }),
      });
      count += 1;
      if (streaming && windowSec === undefined) windowlessStreaming += 1;
      if (
        release?.stem.startsWith('sense-voice-') &&
        release.windowSec !== undefined
      ) {
        senseVoiceWindows.add(release.windowSec);
      }
    }
    expect(count).toBeGreaterThanOrEqual(2237);
    expect(windowlessStreaming).toBeGreaterThan(0);
    // These are the SenseVoice windows. Other fixture families also use shorter windows.
    expect([...senseVoiceWindows].sort((a, b) => a - b)).toEqual([
      5, 8, 10, 13, 15, 18, 20, 23, 25, 28, 30,
    ]);
  });

  it.each([
    [
      'sherpa-onnx-qnn-QCS9100-binary-1-seconds-zipformer-ctc-zh-2025-07-03-int8.tar.bz2',
      {
        soc: 'QCS9100',
        windowSec: 1,
        streaming: false,
        stem: 'zipformer-ctc-zh-2025-07-03-int8',
      },
    ],
    [
      'sherpa-onnx-qnn-SM8850-binary-moonshine-tiny-ja-10s.tar.bz2',
      {
        soc: 'SM8850',
        windowSec: 10,
        streaming: false,
        stem: 'moonshine-tiny-ja',
      },
    ],
    [
      'sherpa-onnx-qnn-SM8650-binary-parakeet-tdt-0.6b-v2-13s-transducer.tar.bz2',
      {
        soc: 'SM8650',
        windowSec: 13,
        streaming: false,
        stem: 'parakeet-tdt-0.6b-v2-transducer',
      },
    ],
    [
      'sherpa-onnx-qnn-SM8850-binary-nemotron-3.5-asr-streaming-0.6b-1120ms.tar.bz2',
      {
        soc: 'SM8850',
        streaming: true,
        stem: 'nemotron-3.5-asr-streaming-0.6b-1120ms',
      },
    ],
  ])('parses the known window and stem of %s', (name, release) => {
    expect(parseQnnReleaseName(name)).toEqual(release);
  });

  it('uses the native SoC suffix grammar and requires the complete release prefix', () => {
    expect(
      parseQnnReleaseName('sherpa-onnx-qnn-sm8450-ac-binary-5-seconds-model')
        ?.soc
    ).toBe('SM8450');
    expect(parseQnnReleaseName('sherpa-onnx-qnn-SM84500-binary-model')).toEqual(
      { soc: 'SM8450', streaming: false, stem: 'model' }
    );
    expect(
      parseQnnReleaseName('sherpa-onnx-qnn-SM84501234-binary-model')
    ).toBeUndefined();
    expect(
      parseQnnReleaseName('mirror-sherpa-onnx-qnn-SM8450-binary-model')
    ).toBeUndefined();
  });
});

describe('qnnReleaseMatchesDevice', () => {
  const meta = {
    qnnRelease: parseQnnReleaseName('sherpa-onnx-qnn-SM8450-binary-model-5s'),
  };
  const device = { eligible: true, reason: 'ok' as const, soc: 'SM8450' };

  it('requires exact equality with the normalized device SoC', () => {
    expect(qnnReleaseMatchesDevice(meta, device)).toBe(true);
    expect(qnnReleaseMatchesDevice(meta, { ...device, soc: 'SM8475' })).toBe(
      false
    );
    expect(qnnReleaseMatchesDevice(meta, { ...device, soc: 'SM84500' })).toBe(
      false
    );
    expect(qnnReleaseMatchesDevice({}, device)).toBe(false);
  });

  it('rejects ineligible and unknown devices', () => {
    expect(qnnReleaseMatchesDevice(meta, { ...device, eligible: false })).toBe(
      false
    );
    expect(
      qnnReleaseMatchesDevice(meta, { ...device, reason: 'soc_unknown' })
    ).toBe(false);
    expect(qnnReleaseMatchesDevice(meta, { ...device, soc: null })).toBe(false);
  });
});
