import * as fs from 'fs';
import * as path from 'path';
import { sdkError } from '../sdkError';
import { exportVideo } from '../videobuffer';
import { encodeMixPlan } from '../audiomix/wire';

/**
 * JS errors carry their code like native rejections do (`error.code`), and
 * the message keeps the `CODE: detail` text.
 */
describe('sdkError', () => {
  it('has the code as `code` and at the start of the message', () => {
    const e = sdkError('VIDEO_INVALID_ARGUMENT', 'canvas must be an object');
    expect(e).toBeInstanceOf(Error);
    expect(e.code).toBe('VIDEO_INVALID_ARGUMENT');
    expect(e.message).toBe('VIDEO_INVALID_ARGUMENT: canvas must be an object');
  });

  it('does not add the code twice when the message already starts with it', () => {
    const e = sdkError(
      'ALIGNMENT_OUT_OF_MEMORY',
      'ALIGNMENT_OUT_OF_MEMORY: no memory'
    );
    expect(e.code).toBe('ALIGNMENT_OUT_OF_MEMORY');
    expect(e.message).toBe('ALIGNMENT_OUT_OF_MEMORY: no memory');
  });

  it('carries cause, userInfo and extra fields', () => {
    const cause = new Error('inner');
    const e = sdkError('X_FAILED', 'went wrong', {
      cause,
      userInfo: { provider: 'cpu', phase: 'run' },
      assign: { completion: { reason: 'error' } },
    });
    expect((e as Error & { cause?: unknown }).cause).toBe(cause);
    expect(e.userInfo).toEqual({ provider: 'cpu', phase: 'run' });
    expect((e as unknown as { completion: unknown }).completion).toEqual({
      reason: 'error',
    });
    expect(Object.keys(sdkError('X_FAILED', 'plain'))).toEqual(['code']);
  });

  it('is what the editor validation throws', async () => {
    await expect(
      exportVideo(
        'vid_off_00000000-0000-0000-0000-000000000001',
        {
          kind: 'fs',
          path: '/tmp/x.mp4',
        } as never,
        'mp4',
        { canvas: { width: 0, height: 10 } }
      )
    ).rejects.toMatchObject({
      code: 'VIDEO_INVALID_ARGUMENT',
      message: expect.stringMatching(/^VIDEO_INVALID_ARGUMENT: canvas.width/),
    });
    await expect(
      exportVideo(
        'vid_off_00000000-0000-0000-0000-000000000001',
        {
          kind: 'fs',
          path: '/tmp/x.mp4',
        } as never,
        'mp4',
        {
          overlays: [{ image: { kind: 'fs', path: '/a.png' } } as never],
        }
      )
    ).rejects.toMatchObject({ code: 'VIDEO_INVALID_ARGUMENT' });
    expect(() =>
      encodeMixPlan({
        clips: [],
        ducking: [{ targets: [], triggers: [], attackUs: -1 }],
      })
    ).toThrow(expect.objectContaining({ code: 'AUDIO_MIX_INVALID_PLAN' }));
  });

  describe('source guards', () => {
    const root = path.join(__dirname, '..');
    const sources: Array<{ rel: string; text: string }> = [];
    const walk = (dir: string) => {
      for (const name of fs.readdirSync(dir)) {
        const p = path.join(dir, name);
        if (fs.statSync(p).isDirectory()) {
          if (name !== '__tests__') walk(p);
        } else if (/\.tsx?$/.test(name)) {
          sources.push({
            rel: path.relative(root, p),
            text: stripComments(fs.readFileSync(p, 'utf8')),
          });
        }
      }
    };
    /** Removes `//` and block comments (keeps strings; newlines stay so a line is a line). */
    function stripComments(text: string): string {
      return text
        .replace(/\/\*[\s\S]*?\*\//g, (m) => m.replace(/[^\n]/g, ' '))
        .replace(/(^|[^:'"`\\])\/\/[^\n]*/g, '$1');
    }
    walk(root);

    /** Files that may build an `Error` themselves, each with its reason. */
    const NEW_ERROR_EXCEPTIONS: Record<string, string> = {
      'sdkError.ts': 'the one builder of a coded error',
      'NativeSherpaOnnx.ts':
        'TurboModule spec surface: the stand-in module of an environment without the native module',
    };

    it('builds no Error in src outside sdkError (no `new Error`, `new TypeError`, ...)', () => {
      const construct =
        /\bnew\s+(?:Error|TypeError|RangeError|SyntaxError|EvalError|URIError|AggregateError)\s*\(/g;
      expect(sources.length).toBeGreaterThan(100);
      const offenders: string[] = [];
      for (const { rel, text } of sources) {
        if (rel in NEW_ERROR_EXCEPTIONS) continue;
        for (let m = construct.exec(text); m; m = construct.exec(text)) {
          const line = text.slice(0, m.index).split('\n').length;
          offenders.push(`${rel}:${line}`);
        }
      }
      expect(offenders).toEqual([]);
    });

    it('keeps the exception list free of files that no longer build an Error', () => {
      const construct = /\bnew\s+(?:Error|TypeError|RangeError)\s*\(/;
      for (const name of Object.keys(NEW_ERROR_EXCEPTIONS)) {
        const file = sources.find((s) => s.rel === name);
        expect({ name, builds: !!file && construct.test(file.text) }).toEqual({
          name,
          builds: true,
        });
      }
    });

    /** Files whose `sdkError(...)` first argument is a variable, each with the reason. */
    const DYNAMIC_CODE_FILES: Record<string, string> = {
      'sdkError.ts': 'the builder itself and its thin wrappers',
      'engine/engineLifecycle.ts':
        'createEngineLifecycle takes the module destroyed code of the caller',
      'livePipeline/pipelineHandle.ts':
        'assertNoActivePipeline takes the module code of the caller',
      'provider.ts': 'sdkInitError / sdkRunError take the code of the caller',
      'nativeBridge/nativeErrors.ts': 'the code of a native rejection',
      'reader/api.ts': 'readerError takes the code of the caller',
      'detect/resolveModelInput.ts': 'file IO helper that takes the code',
      'detect/customConfigResolver.ts':
        'createInvalidArgumentError takes the module code of the caller',
      'fileio/platformValidation.ts': 'createFileIOError takes the code',
      'audiobuffer/streamingPipelineControl.ts':
        'the module code of a failed pipeline, sent by native',
      'audiobuffer/index.ts': 'the code of a native ingest event',
      'videobuffer/index.ts': 'the code of a native event',
      'segment/validation.ts': 'the code the calling feature passes',
      'pad/assetPack.ts': 'the code of a native delivery failure',
      'download/sources/errors.ts': 'the code of a native download failure',
      'diarization/streaming.ts': 'native code mapped by diarizationCode()',
      'diarization/index.ts': 'native code of the recluster result',
      'stt/index.ts': 'native code of a failed segment',
    };

    /** Every table of the catalog: name -> member -> code. */
    function catalogTables(): Map<string, Record<string, string>> {
      const tables = new Map<string, Record<string, string>>();
      const tableRe =
        /export const (\w*(?:ErrorCode|ERROR_CODES))\s*=\s*\{([\s\S]*?)\n\}\s*as const/g;
      for (const { text } of sources) {
        for (const m of text.matchAll(tableRe)) {
          const entries: Record<string, string> = {};
          for (const e of m[2]!.matchAll(
            /(\w+):\s*['"]([A-Z][A-Z0-9_]*)['"]/g
          )) {
            entries[e[1]!] = e[2]!;
          }
          tables.set(m[1]!, entries);
        }
      }
      return tables;
    }

    it('gives sdkError / sdkInitError / sdkRunError a catalog code', () => {
      const tables = catalogTables();
      expect(tables.size).toBeGreaterThan(40);
      const catalog = new Set(
        [...tables.values()].flatMap((t) => Object.values(t))
      );
      const call = /\bsdk(?:Init|Run)?Error\(\s*([^,)]+?)\s*[,)]/g;
      const offenders: string[] = [];
      for (const { rel, text } of sources) {
        if (rel in DYNAMIC_CODE_FILES) continue;
        for (let m = call.exec(text); m; m = call.exec(text)) {
          const arg = m[1]!;
          const line = text.slice(0, m.index).split('\n').length;
          const literal = /^['"`]([A-Z][A-Z0-9_]*)['"`]$/.exec(arg);
          const member = /^(\w+)\.(\w+)$/.exec(arg);
          const ok = literal
            ? catalog.has(literal[1]!)
            : member
            ? member[2]! in (tables.get(member[1]!) ?? {})
            : false;
          if (!ok) offenders.push(`${rel}:${line} ${arg}`);
        }
      }
      expect(offenders).toEqual([]);
    });
  });
});
