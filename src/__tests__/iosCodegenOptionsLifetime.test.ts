/**
 * iOS bridge methods copy codegen option structs before deferring work.
 *
 * A TurboModule method that takes a codegen struct by reference
 * (`JS::NativeSherpaOnnx::XxxOptions &options`) gets a reference into the
 * call's own storage. The struct is gone once the method returns, so a block
 * that runs afterwards (model lifecycle, inference, detect and pipeline
 * queues, dispatch_async, ...) and reads `options.foo()` reads freed memory
 * and crashes with SIGSEGV. The fields have to be copied into owned locals
 * before the first deferred block, and only those locals may be captured.
 *
 * This is a text heuristic over `ios/**\/*.mm`: after the first deferral
 * marker in a method body, the struct parameter name must not appear again.
 */
import * as fs from 'fs';
import * as path from 'path';

const IOS_DIR = path.resolve(__dirname, '..', '..', 'ios');

/** Marks the point after which the body may run once the method has returned. */
const DEFERRAL_MARKER =
  /\b(?:SherpaOnnxRun\w+|dispatch_(?:async|after|barrier_async|group_async))\s*\(|\^\s*[({]/;

function mmFiles(dir: string): string[] {
  const out: string[] = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      out.push(...mmFiles(full));
    } else if (entry.name.endsWith('.mm')) {
      out.push(full);
    }
  }
  return out;
}

/** Blanks comments and string literals (keeps offsets and line breaks). */
function stripCommentsAndStrings(src: string): string {
  const blank = (m: string) => m.replace(/[^\n]/g, ' ');
  return src
    .replace(/\/\*[\s\S]*?\*\//g, blank)
    .replace(/\/\/[^\n]*/g, blank)
    .replace(/"(?:\\.|[^"\\\n])*"/g, blank);
}

/** Offset just past the `}` that matches the `{` at `open`. */
function matchBrace(src: string, open: number): number {
  let depth = 0;
  for (let i = open; i < src.length; i++) {
    if (src[i] === '{') depth++;
    else if (src[i] === '}' && --depth === 0) return i + 1;
  }
  return src.length;
}

function lineOf(src: string, offset: number): number {
  return src.slice(0, offset).split('\n').length;
}

export function findDanglingOptionReads(
  file: string,
  source: string
): string[] {
  const src = stripCommentsAndStrings(source);
  const problems: string[] = [];
  const param = /JS::NativeSherpaOnnx::\w+\s*&\s*\)?\s*(\w+)/g;
  for (let m = param.exec(src); m; m = param.exec(src)) {
    const name = m[1] as string;
    const open = src.indexOf('{', m.index);
    if (open < 0) continue;
    const body = src.slice(open, matchBrace(src, open));
    const marker = DEFERRAL_MARKER.exec(body);
    if (!marker) continue;
    const afterMarker = body.slice(marker.index + marker[0].length);
    const use = new RegExp(`\\b${name}\\b`).exec(afterMarker);
    if (use) {
      const offset = open + marker.index + marker[0].length + use.index;
      problems.push(
        `${path.relative(IOS_DIR, file)}:${lineOf(src, offset)}: ` +
          `codegen struct "${name}" is used after the first deferred block ` +
          `(line ${lineOf(src, open + marker.index)}); copy its fields into ` +
          `locals before dispatching`
      );
    }
  }
  return problems;
}

describe('iOS codegen option structs', () => {
  it('are not read inside deferred blocks', () => {
    const problems = mmFiles(IOS_DIR).flatMap((file) =>
      findDanglingOptionReads(file, fs.readFileSync(file, 'utf8'))
    );
    expect(problems).toEqual([]);
  });

  it('flags a struct read inside a lifecycle block', () => {
    const bad = `
- (void)initializeFoo:(NSString *)id
                options:(JS::NativeSherpaOnnx::FooInitBridgeOptions &)options
                resolve:(RCTPromiseResolveBlock)resolve {
  SherpaOnnxRunModelLifecycle(@"foo", ^{
    NSString *mode = options.initMode();
  });
}
`;
    expect(findDanglingOptionReads('Foo.mm', bad)).toHaveLength(1);
  });

  it('accepts fields copied before the block', () => {
    const good = `
- (void)initializeFoo:(NSString *)id
                options:(JS::NativeSherpaOnnx::FooInitBridgeOptions &)options
                resolve:(RCTPromiseResolveBlock)resolve {
  NSString *mode = options.initMode();
  // options is mentioned in a comment and "options.x()" in a string only
  SherpaOnnxRunModelLifecycle(@"foo", ^{
    NSLog(@"options.initMode() %@", mode);
  });
}
`;
    expect(findDanglingOptionReads('Foo.mm', good)).toEqual([]);
  });
});
