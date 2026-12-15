import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');

function walk(dir: string, out: string[] = []): string[] {
  for (const e of fs.readdirSync(path.join(root, dir), {
    withFileTypes: true,
  })) {
    const p = `${dir}/${e.name}`;
    if (e.isDirectory()) walk(p, out);
    else if (e.isFile()) out.push(p);
  }
  return out;
}

const DETECT = 'android/src/main/cpp/jni/model_detect';
const SHARED = `${DETECT}/common/sherpa-onnx-model-detect-helper`;
const sources = walk(DETECT).filter((f) => /\.(cpp|h|mm)$/.test(f));

describe('detect quantization rule', () => {
  it('has one per-file chooser: no detector filters by quantization itself', () => {
    expect(sources.length).toBeGreaterThan(20);
    const offenders = sources.filter((f) => {
      if (f.startsWith(SHARED)) return false;
      return /\bMatchesQuantization\s*\(/.test(
        fs.readFileSync(path.join(root, f), 'utf8')
      );
    });
    // Detectors go through ChooseBestModelFile / FindOnnxByAnyToken* or PreferQuantizedIndices,
    // which prefer the requested variant and fall back to the other one.
    expect(offenders).toEqual([]);
  });

  it('never fails a detect because the requested quantization is missing', () => {
    const offenders = sources.filter((f) =>
      /requested quantization/i.test(
        fs.readFileSync(path.join(root, f), 'utf8')
      )
    );
    expect(offenders).toEqual([]);
  });

  it('keeps the fallback in the shared chooser', () => {
    const cpp = fs.readFileSync(path.join(root, `${SHARED}.cpp`), 'utf8');
    expect(cpp).toContain('return chosen.empty() ? fallback : chosen;');
    expect(cpp).toContain('std::vector<size_t> PreferQuantizedIndices(');
  });
});
