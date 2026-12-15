import { readdirSync } from 'fs';
import { join } from 'path';
import { section, source } from '../../../test/jest/nativeResultShape';

const jni = 'android/src/main/cpp/jni';
const kotlin = 'android/src/main/java/com/sherpaonnx';

function bridgeSources(root: string, suffix: RegExp) {
  const files: string[] = [];
  function walk(dir: string) {
    for (const entry of readdirSync(dir, { withFileTypes: true })) {
      const file = join(dir, entry.name);
      if (entry.isDirectory()) walk(file);
      else if (suffix.test(file)) files.push(file);
    }
  }
  walk(root);
  return files;
}

it('keeps detect and init builders and duplicate field lists out of bridges', () => {
  const banned =
    /(?:detect(?:Result|Map)ToWritable|initResultToWritable|unifiedDetectHashMapToWritableMap|\w*DetectResultTo(?:Dict|Java)|TtsInitResultDict|InitResultMap|BuildDetectedModelsList|JniPutDetectedModels|DetectedModelList)\s*\(|["'](?:detectedModels|detectionSources|isStreaming|lexiconLanguages)["']/;
  const files = [
    ...bridgeSources(kotlin, /\.kt$/),
    ...bridgeSources(
      jni,
      /(?:-jni\.cpp|-wrapper\.cpp|jni-common\.[ch].*|jni_engine_registry\.h)$/
    ),
    ...bridgeSources('ios', /\.mm$/),
  ];
  expect(files.filter((file) => banned.test(source(file)))).toEqual([]);
});

it('routes every single and batch detector through the same converter', () => {
  const module = source(jni + '/module/sherpa-onnx-module-jni.cpp');
  const ocr = source(jni + '/ocr/sherpa-onnx-ocr-jni.cpp');
  const detectors = (module + ocr).match(/Java_\w+_nativeDetect\w*\([^]*?\n}/g);
  expect(detectors).toHaveLength(15);
  for (const body of detectors ?? []) {
    expect(body).toContain('BuildDetectResultValue(');
    expect(body).toMatch(/JniResult\(env,[^]*?BuildDetectResultValue\(/);
    expect(body).toMatch(/JniResult\(env, \[&\] \{[^]*?::Detect\w*\(/);
    expect(body.split('JniResult(')[0]).not.toMatch(/::Detect\w*\(/);
    expect(body).not.toContain('SoValueToJObject(');
    expect(body).not.toMatch(/NewHashMap\(|Put(?:String|Boolean)\(/);
  }
  const ios = bridgeSources('ios', /\.mm$/).map(source).join('\n');
  expect(
    ios.match(/SoValueToNSDictionary\(sherpaonnx::BuildDetectResultValue\(/g)
  ).toHaveLength(15);
});

it('converts init successes inside the guarded load on both platforms', () => {
  const registry = source(jni + '/jni_engine_registry.h');
  expect(registry).toMatch(/SoReinitGuarded\(\s*registry, module, id,/);
  expect(registry).toMatch(
    /result = load\(engine, config\);[^]*?JniInitSuccess\(env, describe\(config, result\)\);\s*}\s*return result.success;/
  );
  const files = bridgeSources('ios', /\.mm$/);
  const ios = files.map(source).join('\n');
  expect(
    ios.match(
      /if \(load\.success\) payload = SoValueToNSDictionary\([^;]+;\s*return load.success;/g
    )
  ).toHaveLength(15);
  expect(ios).toMatch(
    /\*payload = SoValueToNSDictionary\(sherpaonnx::BuildTtsInitJsValue\([^;]+;\s*}\s*return load->success;/
  );
});

// Match the body that contains the conversion. A handler on a later method
// cannot catch an exception thrown on this method's queue.
function blockEnd(text: string, open: number) {
  let depth = 0;
  for (let i = open; i < text.length; i++) {
    if (text[i] === '{') depth++;
    if (text[i] === '}' && --depth === 0) return i + 1;
  }
  throw new Error('Unclosed native bridge block');
}

it('catches native exceptions at every iOS detect and init conversion', () => {
  const missing: string[] = [];
  let initConversions = 0;
  for (const file of bridgeSources('ios', /\.mm$/)) {
    const text = source(file).replace(/\/\/[^\n]*|\/\*[^]*?\*\//g, '');
    const calls = text.matchAll(
      /BuildDetectResultValue\s*\(|SoValueToNSDictionary\s*\(\s*sherpaonnx::Build\w*Init\w*Value\s*\(/g
    );
    for (const call of calls) {
      const before = text.slice(0, call.index);
      const start = before.lastIndexOf('@try');
      const end = start < 0 ? -1 : blockEnd(text, text.indexOf('{', start));
      if (end > call.index) {
        const handlers = text
          .slice(end)
          .match(
            /^\s*@catch\s*\(NSException\s*\*\w+\)\s*\{([^{}]*)\}\s*@catch\s*\(\.\.\.\)\s*\{([^{}]+)\}/
          );
        if (!handlers) {
          missing.push(file + ' ' + call[0]);
        } else if (call[0].startsWith('BuildDetect')) {
          const rejectCode = /reject\(([^,]+),/;
          const code = handlers[1]!.match(rejectCode)?.[1];
          expect(code).toBeDefined();
          expect(handlers[2]!.match(rejectCode)?.[1]).toBe(code);
        }
      } else if (call[0].startsWith('BuildDetect')) {
        missing.push(file + ' ' + call[0]);
      }

      // Init conversions run inside the guarded load, including helpers
      // called from the lifecycle queue that have no local Objective-C try.
      if (call[0].startsWith('SoValue')) {
        initConversions++;
        const load = before.match(
          /SoReinitGuarded\([^;{}]*?\[&\]\([^)]*\)\s*\{[^}]*$/
        );
        if (!load) missing.push(file + ' ' + call[0]);
      }
    }
  }
  expect(missing).toEqual([]);
  expect(initConversions).toBe(16);
  const core = 'android/src/main/cpp';
  expect(source(core + '/common/init/SoGuardedReinit.h')).toMatch(
    /GuardNativeRunReport\(module,[^]*?registry\.reinit\(/
  );
  expect(
    section(core + '/ort/NativeRunGuard.h', 'bool GuardNativeRunReport(', '\n}')
  ).toMatch(
    /bool GuardNativeRunReport\([^]*?try\s*\{\s*std::forward<F>\(fn\)\(\);[^]*?catch\s*\(\.\.\.\)/
  );
});
