/**
 * `ppocr.enableOrientationClassifier` crosses the bridge under its public
 * name and both native readers (Kotlin, iOS) read that key: an unknown key
 * is silently ignored on device.
 */
import { readFileSync } from 'fs';
import { join } from 'path';
import { buildOcrInitBridgeOptions } from '../ocrNativeBridge';

jest.mock('../../detect/resolveModelInput', () => ({
  resolveFileSourceForModelInit: jest.fn(async () => '/models/ppocr'),
}));

const ROOT = join(__dirname, '..', '..', '..');
const KOTLIN = readFileSync(
  join(
    ROOT,
    'android/src/main/java/com/sherpaonnx/ocr/facade/SherpaOnnxOcrHelper.kt'
  ),
  'utf8'
);
const IOS = readFileSync(
  join(ROOT, 'ios/ocr/bridge/SherpaOnnx+OCR.mm'),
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

  it('both native readers read enableOrientationClassifier', () => {
    expect(KOTLIN).toContain('hasKey("enableOrientationClassifier")');
    expect(KOTLIN).toContain('getBoolean("enableOrientationClassifier")');
    expect(IOS).toContain('options[@"enableOrientationClassifier"]');
  });
});
