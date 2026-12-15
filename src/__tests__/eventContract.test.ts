/**
 * Event-name contract guard.
 *
 * The event names are string literals in four places: the TS `addListener` calls, the Kotlin
 * `emit` calls (plus the `EVENT_NAME` constant of the memory monitor and the JNI emitters of the
 * video and codec events), the Objective-C `sendEventWithName:` calls and the iOS
 * `supportedEvents` list. This test ties them together:
 *
 * - everything iOS emits is in `supportedEvents`, and everything in `supportedEvents` is emitted,
 * - Android emits exactly the `supportedEvents` (every event has a source on both platforms),
 * - everything TS subscribes to on the native emitter is in `supportedEvents` (the video preview
 *   `player.addListener` events are local to the JS player),
 * - the two events nothing ever emitted (`pipelineLiveTextError`, `pipelineLiveSegmentError`)
 *   stay gone.
 */
import * as fs from 'fs';
import * as path from 'path';

const ROOT = path.resolve(__dirname, '..', '..');

function walk(dir: string, ext: RegExp, skip: RegExp, out: string[] = []) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      if (!skip.test(full)) walk(full, ext, skip, out);
    } else if (ext.test(entry.name)) {
      out.push(full);
    }
  }
  return out;
}

const read = (file: string) => fs.readFileSync(file, 'utf8');
const SKIP =
  /node_modules|[\\/]build[\\/]|[\\/]\.cxx|[\\/]__tests__|[\\/]test[\\/]/;

function collect(files: string[], pattern: RegExp): Set<string> {
  const out = new Set<string>();
  for (const file of files) {
    for (const match of read(file).matchAll(pattern)) {
      out.add((match[1] ?? match[2])!);
    }
  }
  return out;
}

const iosFiles = walk(path.join(ROOT, 'ios'), /\.(mm|m|h)$/, SKIP);
const androidFiles = walk(
  path.join(ROOT, 'android', 'src', 'main', 'java'),
  /\.(kt|java)$/,
  SKIP
);
const androidJniFiles = walk(
  path.join(ROOT, 'android', 'src', 'main', 'cpp'),
  /\.(cpp|h)$/,
  SKIP
);
const tsFiles = walk(path.join(ROOT, 'src'), /\.tsx?$/, SKIP);

const supportedEventsSource =
  /supportedEvents\s*\{\s*return\s*@\[([\s\S]*?)\];/.exec(
    read(path.join(ROOT, 'ios', 'SherpaOnnx.mm'))
  )![1]!;
const supported = new Set(
  [...supportedEventsSource.matchAll(/@"([A-Za-z]+)"/g)].map((m) => m[1]!)
);

const iosEmitted = collect(
  iosFiles,
  /(?:sendEventWithName:|pa_mic_emit\()\s*@"([A-Za-z]+)"/g
);
// Kotlin: `.emit("name", ...)` and the two helpers that wrap it.
const androidEmitted = collect(
  androidFiles,
  /(?:\.emit|emitDeviceEvent|emitForegroundDownloadEvent)\(\s*"([A-Za-z]+)"/g
);
// Kotlin constant of the memory monitor; C++ JNI emitters: `NewStringUTF("<name>Event")` and
// `EmitVideoEvent("<name>", ...)`.
for (const name of collect(androidFiles, /\bEVENT_NAME\s*=\s*"([A-Za-z]+)"/g)) {
  androidEmitted.add(name);
}
for (const name of collect(
  androidJniFiles,
  /(?:NewStringUTF|EmitVideoEvent)\(\s*"((?:SherpaOnnx\w*Event))"/g
)) {
  androidEmitted.add(name);
}
const tsSubscribed = collect(
  tsFiles,
  /(?<!\bplayer)\.addListener\(\s*['"]([A-Za-z]+)['"]/g
);
// `withNativeOperation` / `subscribeOperationProgress` subscribe to the `eventName` they are given.
for (const name of collect(tsFiles, /\beventName:\s*['"]([A-Za-z]+)['"]/g)) {
  tsSubscribed.add(name);
}
const OPERATION_PROGRESS_HELPER = path.join(
  ROOT,
  'src',
  'pipeline',
  'operationProgress.ts'
);

describe('event contract', () => {
  it('finds the three event sets', () => {
    expect(supported.size).toBeGreaterThan(30);
    expect(iosEmitted.size).toBeGreaterThan(30);
    expect(androidEmitted.size).toBeGreaterThan(20);
    expect(tsSubscribed.size).toBeGreaterThan(15);
  });

  it('declares on iOS exactly the events iOS emits', () => {
    expect([...iosEmitted].sort()).toEqual([...supported].sort());
  });

  it('has Android emit exactly the declared events', () => {
    expect([...androidEmitted].sort()).toEqual([...supported].sort());
  });

  it('subscribes in TS only to declared events', () => {
    expect([...tsSubscribed].filter((e) => !supported.has(e)).sort()).toEqual(
      []
    );
  });

  it('does not bring back the events nothing ever emitted', () => {
    for (const name of ['pipelineLiveTextError', 'pipelineLiveSegmentError']) {
      expect(supported.has(name)).toBe(false);
      expect(tsSubscribed.has(name)).toBe(false);
      expect(iosEmitted.has(name)).toBe(false);
      expect(androidEmitted.has(name)).toBe(false);
    }
  });

  it('keeps TS addListener names literal so this guard sees them', () => {
    const calls = tsFiles.reduce(
      (n, file) =>
        n + (read(file).match(/(?<!\bplayer)\.addListener\(/g) ?? []).length,
      0
    );
    const nonLiteral: string[] = [];
    for (const file of tsFiles) {
      // The one helper that subscribes to a caller-given `eventName` (a literal at every call site).
      if (file === OPERATION_PROGRESS_HELPER) continue;
      const text = read(file);
      for (const match of text.matchAll(
        /(?<!\bplayer)\.addListener\(\s*([^'"\s)][^,)]*)/g
      )) {
        nonLiteral.push(`${path.relative(ROOT, file)}: ${match[1]}`);
      }
      for (const match of text.matchAll(
        /\beventName:\s*(?!string\b)([^'"\s][^,}\n]*)/g
      )) {
        nonLiteral.push(`${path.relative(ROOT, file)}: eventName ${match[1]}`);
      }
    }
    expect(calls).toBeGreaterThan(15);
    expect(nonLiteral).toEqual([]);
  });
});
