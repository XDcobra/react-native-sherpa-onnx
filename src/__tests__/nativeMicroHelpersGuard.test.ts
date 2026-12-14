import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const exists = (p: string) => fs.existsSync(path.join(root, p));
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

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

const CPP = 'android/src/main/cpp';
const J = 'android/src/main/java/com/sherpaonnx';

describe('native micro-helpers live in one place', () => {
  it('has exactly one SherpaOnnxJSI.cpp / .h, in the shared audiobuffer tree', () => {
    for (const ext of ['cpp', 'h']) {
      expect(exists(`${CPP}/audiobuffer/SherpaOnnxJSI.${ext}`)).toBe(true);
      expect(exists(`ios/audiobuffer/SherpaOnnxJSI.${ext}`)).toBe(false);
      expect(exists(`${CPP}/jni/audiobuffer/SherpaOnnxJSI.${ext}`)).toBe(false);
    }
    const all = [...walk('ios'), ...walk(CPP)].filter((f) =>
      /\/SherpaOnnxJSI\.(cpp|h)$/.test(f)
    );
    expect(all).toEqual([
      `${CPP}/audiobuffer/SherpaOnnxJSI.cpp`,
      `${CPP}/audiobuffer/SherpaOnnxJSI.h`,
    ]);
    const cmake = read(`${CPP}/CMakeLists.txt`);
    expect(cmake).toContain('audiobuffer/SherpaOnnxJSI.cpp');
    expect(cmake).not.toContain('jni/audiobuffer/SherpaOnnxJSI.cpp');
  });

  it('defines OptionalUtf8String only in ios/common/SoObjC.h', () => {
    const def = /std::optional<std::string>\s+OptionalUtf8String\s*\(/;
    const defs = walk('ios')
      .filter((f) => /\.(mm|h|hpp|m)$/.test(f))
      .filter((f) => def.test(read(f)));
    expect(defs).toEqual(['ios/common/SoObjC.h']);
  });

  it('keeps the iOS dictionary path fillers as thin wrappers on StringMapFromDictionary', () => {
    const files = walk('ios').filter((f) => /\.mm$/.test(f));
    const filler = /Fill\w*PathsFromDict\s*\([^)]*\)\s*\{([\s\S]*?)\n\}/g;
    let seen = 0;
    for (const f of files) {
      const src = read(f);
      for (const m of src.matchAll(filler)) {
        seen++;
        const body = m[1] ?? '';
        expect(`${f}: ${body}`).not.toMatch(
          /std::map<std::string,\s*std::string>/
        );
        expect(`${f}: ${body}`).not.toMatch(/for\s*\(/);
        expect(`${f}: ${body}`).toContain('StringMapFromDictionary');
      }
      if (f !== 'ios/common/SoObjC.h') {
        expect(src).not.toMatch(
          /std::map<std::string,\s*std::string>\s+pathMap;\s*for\s*\(NSString/
        );
      }
    }
    expect(seen).toBeGreaterThanOrEqual(10);
  });

  it('has no file-local CopyJstring / HashMapToStringMap / NewHashMap / CopyFloatArray in the JNI layer', () => {
    const files = walk(`${CPP}/jni`).filter((f) => /\.(cpp|h)$/.test(f));
    const forbidden: RegExp[] = [
      /^\s*std::string\s+CopyJstring\s*\(/m,
      /^\s*(?:static\s+)?std::map<std::string,\s*std::string>\s+(?:Java)?HashMapToStringMap\s*\(/m,
      /^\s*jobject\s+NewHashMap\s*\(/m,
      /^\s*std::vector<float>\s+CopyFloatArray\s*\(/m,
    ];
    for (const f of files) {
      if (f.endsWith('/jni_common.h')) continue;
      const src = read(f);
      for (const re of forbidden) {
        expect(`${f} ${re}: ${re.test(src)}`).toBe(`${f} ${re}: false`);
      }
    }
    const common = read(`${CPP}/jni/jni_common.h`);
    expect(common).toContain('JavaHashMapToStringMap');
    expect(common).toContain('JStringToUtf8');
  });

  it('keeps JNI string reads off the modified-UTF-8 GetStringUTFChars in the migrated bindings', () => {
    for (const f of [
      'alignment/sherpa-onnx-alignment-jni.cpp',
      'stt/sherpa-onnx-stt-jni.cpp',
      'stt/sherpa-onnx-online-stt-jni.cpp',
      'tts/sherpa-onnx-tts-jni.cpp',
      'segment/sherpa-onnx-pyannote-segmentation-jni.cpp',
      'model_detect/common/sherpa-onnx-detect-jni-common.cpp',
    ]) {
      expect(read(`${CPP}/jni/${f}`)).not.toContain('GetStringUTFChars');
    }
    expect(
      read(`${CPP}/jni/alignment/sherpa-onnx-alignment-jni.cpp`)
    ).not.toMatch(/^std::string\s+JStringToUtf8\s*\(/m);
  });

  it('shares the punctuation input mode table between C++, iOS and Kotlin', () => {
    const header = read(`${CPP}/punctuation/punct-text-input-mode.h`);
    const cpp = (name: string) =>
      new RegExp(`${name}\\s*=\\s*"?([A-Za-z]+)"?;`).exec(header)?.[1];
    expect(cpp('kInputModeNone')).toBe('none');
    expect(cpp('kInputModeLower')).toBe('lower');
    // The defaults are defined as aliases of the two modes.
    expect(header).toMatch(/kDefaultInputModeOffline\s*=\s*kInputModeNone/);
    expect(header).toMatch(/kDefaultInputModeOnline\s*=\s*kInputModeLower/);

    const kt = read(
      `${J}/punctuation/core/PunctuationTextInputNormalization.kt`
    );
    expect(kt).toMatch(/const val MODE_NONE = "none"/);
    expect(kt).toMatch(/const val MODE_LOWER = "lower"/);
    expect(kt).toMatch(/const val DEFAULT_MODE_OFFLINE = MODE_NONE/);
    expect(kt).toMatch(/const val DEFAULT_MODE_ONLINE = MODE_LOWER/);

    // iOS has no second mode table: resolve goes to the C++ header.
    const hpp = read(
      'ios/punctuation/core/PunctuationTextInputNormalization.hpp'
    );
    expect(hpp).toContain('ResolvePunctuationTextInputMode');
    expect(hpp).not.toMatch(/[=]=\s*"(none|lower)"/);
    for (const f of [
      'ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm',
      'ios/punctuation/bridge/SherpaOnnx+OnlinePunctuation.mm',
    ]) {
      expect(read(f)).not.toMatch(/resolve_mode\([^)]*,\s*"(none|lower)"/);
    }
  });
});
