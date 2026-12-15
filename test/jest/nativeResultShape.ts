import { readFileSync } from 'fs';
import { join } from 'path';

export const source = (file: string) =>
  readFileSync(join(__dirname, '..', '..', file), 'utf8');

// The JNI and Foundation host tests independently compare their output to these
// frozen snapshots. Drop native numeric tags for the JS number comparison.
const snapshots = source('test/cpp/so_value/result_goldens.txt').split('\n');

export function expectNativeShape(name: string, fixture: unknown) {
  const row = snapshots.find((line) => line.startsWith(name + ' '));
  if (!row) throw new Error('Missing native fixture ' + name);
  const json = row
    .slice(name.length + 1)
    .replace(/"=/g, '":')
    .replace(/([:[,])[sid]:/g, '$1')
    .replace(/:b:1/g, ':true')
    .replace(/:b:0/g, ':false');
  expect(fixture).toStrictEqual(JSON.parse(json));
}

// Bound guards to migrated methods. Live events and other results in
// these files have separate contracts.
export function section(file: string, start: string, end: string) {
  const text = source(file);
  const first = text.indexOf(start);
  const last = text.indexOf(end, first + start.length);
  expect(first).toBeGreaterThanOrEqual(0);
  expect(last).toBeGreaterThan(first);
  return text.slice(first, last);
}

export function expectSharedResult(
  kotlin: string,
  ios: string,
  jni: string,
  builder: string
) {
  expect(kotlin).not.toMatch(
    /Arguments\.create(?:Map|Array)\(|\w+ToWritable\(|\.put(?:String|Int|Double|Array|Map|Boolean)\(/
  );
  expect(ios).toContain('SoValueToNSDictionary(');
  expect(ios).toContain(builder);
  expect(ios).not.toMatch(/resolve\(\s*@\{|\w+ResultToDict\(|addObject:\s*@\{/);
  expect(jni).toContain(builder);
  expect(jni).not.toMatch(
    /NewHashMap\(|Put(?:Tag|Compute)Result\(|JniPutDetectedModels\(/
  );
}

// Both converters check the shared builders against fixtures reviewed with the old remaps.
// D-01 makes the public streaming boolean explicit on native misses too.
export function expectDetectShape(
  name: string,
  modelType: string,
  path: string,
  isStreaming: boolean,
  hitFields: Record<string, unknown> = {},
  missFields: Record<string, unknown> = {}
) {
  expectNativeShape(name + '_detect', {
    success: true,
    isStreaming,
    modelType,
    detectedModels: [
      { type: modelType, modelDir: '/m' },
      { type: 'other', modelDir: '' },
    ],
    paths: { [path]: '/file' },
    detectionSources: ['fileListing', 'dirName'],
    languages: [{ iso6391Hint: 'en', id: 'en-US' }],
    quantization: 'int8',
    ...hitFields,
  });
  expectNativeShape(name + '_miss', {
    success: false,
    isStreaming: name === 'tts',
    detectedModels: [],
    error: 'missing',
    ...(name === 'ocr' || name === 'unified' ? {} : { modelType: 'unknown' }),
    ...missFields,
  });
}
