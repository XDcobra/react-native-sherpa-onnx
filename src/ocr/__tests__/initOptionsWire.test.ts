/**
 * `ppocr.enableOrientationClassifier` crosses the bridge under its public
 * name and the shared native option rows (ocr/sherpa-onnx-ocr-init.h, one reader for
 * Kotlin and iOS) read that key: an unknown key is silently ignored on device.
 */
import { readFileSync } from 'fs';
import { join } from 'path';
import { buildOcrInitBridgeOptions } from '../ocrNativeBridge';

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/ppocr'),
    }
  )
);

const ROOT = join(__dirname, '..', '..', '..');
const ROWS = readFileSync(
  join(ROOT, 'android/src/main/cpp/ocr/sherpa-onnx-ocr-init.h'),
  'utf8'
);

describe('OCR init switches on the wire', () => {
  it('sends ppocr.enableOrientationClassifier as enableOrientationClassifier', async () => {
    const bridge = await buildOcrInitBridgeOptions({
      modelSource: { kind: 'fs', path: '/models/ppocr' },
      modelType: 'ppocr',
      ppocr: { enableOrientationClassifier: false },
    });
    expect(bridge).toMatchObject({ enableOrientationClassifier: false });
  });

  it('the shared native option rows read enableOrientationClassifier (one reader for both platforms)', () => {
    expect(ROWS).toMatch(/Bool\(\s*"enableOrientationClassifier"/);
  });
});
