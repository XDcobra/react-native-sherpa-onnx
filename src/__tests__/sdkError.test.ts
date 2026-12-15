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

  it('does not let extras replace the code or the message', () => {
    const e = sdkError('X_FAILED', 'went wrong', {
      assign: { code: 'OTHER', message: 'other', name: 'AbortError' },
    });
    expect(e.code).toBe('X_FAILED');
    expect(e.message).toBe('X_FAILED: went wrong');
    expect(e.name).toBe('AbortError');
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

    /**
     * The SDK error classes: a constructor that requires a catalog code and builds the message
     * through `sdkError(code, message)`, so it starts with `CODE: `. Any other
     * `class X extends Error` is banned.
     */
    const ERROR_CLASS_ALLOWLIST: Record<string, string> = {
      DownloadError: 'download/sources/errors.ts',
      PauseError: 'download/types.ts',
      LiveOfflinePipelineError: 'livePipeline/validation.ts',
      VideoPreviewError: 'videopreview/types.ts',
    };

    const ERROR_NAMES =
      '(?:Error|TypeError|RangeError|SyntaxError|EvalError|URIError|AggregateError)';
    /** Each way to make an error or to reject without a coded one, with a name for the report. */
    const FORBIDDEN: Array<[string, RegExp]> = [
      ['new Error(', new RegExp(`\\bnew\\s+${ERROR_NAMES}\\s*\\(`, 'g')],
      [
        'new (Error)(',
        new RegExp(`\\bnew\\s*\\(\\s*${ERROR_NAMES}\\s*\\)`, 'g'),
      ],
      [
        'Error( without new',
        new RegExp(`(?<![\\w$.])${ERROR_NAMES}\\s*\\((?!\\s*\\))`, 'g'),
      ],
      [
        'new globalThis.Error(',
        new RegExp(
          `\\bnew\\s+(?:globalThis|global|window|self)\\s*\\.\\s*${ERROR_NAMES}\\b`,
          'g'
        ),
      ],
      [
        'alias of Error',
        new RegExp(
          `(?:\\b(?:const|let|var)\\s+[\\w$]+\\s*=|[\\w$]+\\s*=(?!=))\\s*(?:(?:globalThis|global|window|self)\\s*\\.\\s*)?${ERROR_NAMES}\\s*(?=[;,)\\n]|$)`,
          'g'
        ),
      ],
      [
        'Reflect.construct(Error',
        new RegExp(
          `\\bReflect\\s*\\.\\s*construct\\s*\\(\\s*${ERROR_NAMES}\\b`,
          'g'
        ),
      ],
      [
        'throw of a non-Error value',
        /\bthrow\s+(?:['"`{[\d]|-\s*\d|null\b|undefined\b|true\b|false\b)/g,
      ],
      [
        'Promise.reject of a non-Error value',
        /\bPromise\s*\.\s*reject\s*\(\s*(?:['"`{[\d]|null\b|undefined\b|true\b|false\b)/g,
      ],
    ];

    it('builds no Error in src outside sdkError (no `new Error`, `Error(`, alias, `throw` of a literal, ...)', () => {
      expect(sources.length).toBeGreaterThan(100);
      const offenders: string[] = [];
      for (const { rel, text } of sources) {
        if (rel in NEW_ERROR_EXCEPTIONS) continue;
        for (const [what, re] of FORBIDDEN) {
          for (const m of text.matchAll(re)) {
            const line = text.slice(0, m.index).split('\n').length;
            offenders.push(`${rel}:${line} ${what}`);
          }
        }
      }
      expect(offenders).toEqual([]);
    });

    it('recognises every forbidden form (the patterns are not dead)', () => {
      const samples: Record<string, string> = {
        'new Error(': "throw new Error('x');",
        'new (Error)(': "throw new (Error)('x');",
        'Error( without new': "throw Error('x');",
        'new globalThis.Error(': "throw new globalThis.Error('x');",
        'alias of Error': 'const E = Error;',
        'Reflect.construct(Error': "Reflect.construct(Error, ['x']);",
        'throw of a non-Error value': "throw 'x';",
        'Promise.reject of a non-Error value':
          'return Promise.reject({ a: 1 });',
      };
      expect(Object.keys(samples).sort()).toEqual(
        FORBIDDEN.map(([what]) => what).sort()
      );
      for (const [what, re] of FORBIDDEN) {
        expect({
          what,
          hits: [...samples[what]!.matchAll(re)].length > 0,
        }).toEqual({
          what,
          hits: true,
        });
      }
      // What stays allowed.
      const fine =
        "throw sdkError('X_FAILED', 'x'); return Promise.reject(err); x instanceof Error; const e = isError(y);";
      for (const [, re] of FORBIDDEN) {
        expect([...fine.matchAll(re)]).toHaveLength(0);
      }
    });

    it('allows `class X extends Error` only for the SDK error classes, which put the code in the message', () => {
      const extendsError = new RegExp(
        `\\bclass\\s+([\\w$]+)\\s+extends\\s+(?:(?:globalThis|global)\\s*\\.\\s*)?${ERROR_NAMES}\\b`,
        'g'
      );
      const found: Record<string, string> = {};
      for (const { rel, text } of sources) {
        for (const m of text.matchAll(extendsError)) found[m[1]!] = rel;
      }
      expect(found).toEqual(ERROR_CLASS_ALLOWLIST);
      // Their constructors build the message through sdkError (`CODE: detail`).
      for (const [name, rel] of Object.entries(ERROR_CLASS_ALLOWLIST)) {
        const text = sources.find((s) => s.rel === rel)!.text;
        const body = text.slice(text.indexOf(`class ${name}`));
        const ctor = body.slice(body.indexOf('constructor('));
        expect({
          name,
          prefix:
            /super\(\s*sdkError\(/.test(ctor.slice(0, 600)) ||
            /super\(\s*`\$\{\w+\}: /.test(ctor.slice(0, 600)),
        }).toEqual({ name, prefix: true });
      }
    });

    it('puts `CODE: ` at the start of the message of the SDK error classes', () => {
      const { DownloadError } = require('../download/sources/errors');
      const { PauseError } = require('../download/types');
      const {
        LiveOfflinePipelineError,
      } = require('../livePipeline/validation');
      const { VideoPreviewError } = require('../videopreview/types');
      expect(
        new DownloadError('DOWNLOAD_HTTP_STATUS', 'status 500').message
      ).toBe('DOWNLOAD_HTTP_STATUS: status 500');
      expect(
        new DownloadError('DOWNLOAD_HTTP_STATUS', 'DOWNLOAD_HTTP_STATUS: again')
          .message
      ).toBe('DOWNLOAD_HTTP_STATUS: again');
      expect(new PauseError('stt', 'm').message).toMatch(/^DOWNLOAD_PAUSED: /);
      expect(
        new LiveOfflinePipelineError('stt', 'needs a policy').message
      ).toMatch(/^PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: /);
      expect(
        new VideoPreviewError('VIDEO_PREVIEW_INVALID_STATE', 'bad').message
      ).toBe('VIDEO_PREVIEW_INVALID_STATE: bad');
    });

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

    /** The text of the first argument of the call whose `(` is at `open` (strings and brackets aware). */
    function firstArgument(text: string, open: number): string {
      let depth = 0;
      let quote: string | null = null;
      for (let i = open + 1; i < text.length; i++) {
        const c = text[i]!;
        if (quote) {
          if (c === '\\') i++;
          else if (c === quote) quote = null;
        } else if (c === "'" || c === '"' || c === '`') {
          quote = c;
        } else if ('([{'.includes(c)) {
          depth++;
        } else if (')]}'.includes(c)) {
          if (depth === 0) return text.slice(open + 1, i).trim();
          depth--;
        } else if (c === ',' && depth === 0) {
          return text.slice(open + 1, i).trim();
        }
      }
      return text.slice(open + 1).trim();
    }

    it('gives every sdkError / sdkInitError / sdkRunError call a catalog code (per call: only an identifier or member expression is exempt)', () => {
      const tables = catalogTables();
      expect(tables.size).toBeGreaterThan(40);
      const catalog = new Set(
        [...tables.values()].flatMap((t) => Object.values(t))
      );
      const call = /(?<![\w$.])(function\s+)?sdk(?:Init|Run)?Error\s*\(/g;
      const identifier = /^[A-Za-z_$][\w$]*(?:\s*\.\s*[A-Za-z_$][\w$]*)*$/;
      const offenders: string[] = [];
      let checked = 0;
      for (const { rel, text } of sources) {
        for (const m of text.matchAll(call)) {
          if (m[1]) continue; // the definition
          const arg = firstArgument(text, m.index! + m[0].length - 1);
          const line = text.slice(0, m.index).split('\n').length;
          checked++;
          const literal = /^(['"`])([A-Z][A-Z0-9_]*)\1$/.exec(arg);
          if (literal) {
            if (!catalog.has(literal[2]!))
              offenders.push(`${rel}:${line} ${arg}`);
            continue;
          }
          if (!identifier.test(arg)) {
            // A template with a hole, a concatenation, a call, a ternary: not checkable.
            offenders.push(`${rel}:${line} ${arg}`);
            continue;
          }
          // `Table.MEMBER` of a catalog table must name a member of it; any other identifier or
          // member expression (a parameter, `options.code`) is a code the caller passes.
          const member = /^(\w+)\.(\w+)$/.exec(arg);
          const table = member ? tables.get(member[1]!) : undefined;
          if (table && !(member![2]! in table)) {
            offenders.push(`${rel}:${line} ${arg}`);
          }
        }
      }
      expect(checked).toBeGreaterThan(500);
      expect(offenders).toEqual([]);
    });
  });
});

describe('sdkError keeps the userInfo of a converted native error', () => {
  it('copies userInfo from the cause unless one is given', () => {
    const native = Object.assign(new Error('native'), {
      userInfo: { provider: 'cpu' },
    });
    expect(sdkError('X_FAILED', 'm', { cause: native }).userInfo).toEqual({
      provider: 'cpu',
    });
    expect(
      sdkError('X_FAILED', 'm', { cause: native, userInfo: { phase: 'run' } })
        .userInfo
    ).toEqual({ phase: 'run' });
    expect(
      sdkError('X_FAILED', 'm', { cause: new Error('n') }).userInfo
    ).toBeUndefined();
  });
});
