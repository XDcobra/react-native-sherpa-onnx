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

  it('is used for every coded JS error in src (no `new Error("CODE: …")`)', () => {
    const root = path.join(__dirname, '..');
    const raw =
      /new Error\(\s*(['"`][A-Z][A-Z0-9_]{2,}: |`\$\{[A-Z][A-Za-z]+\.[A-Z][A-Z0-9_]+\}: )/;
    const offenders: string[] = [];
    const walk = (dir: string) => {
      for (const name of fs.readdirSync(dir)) {
        const p = path.join(dir, name);
        if (fs.statSync(p).isDirectory()) {
          if (name !== '__tests__') walk(p);
        } else if (/\.tsx?$/.test(name) && name !== 'sdkError.ts') {
          const text = fs.readFileSync(p, 'utf8');
          const re = new RegExp(raw.source, 'g');
          for (let m = re.exec(text); m; m = re.exec(text)) {
            const line = text.slice(0, m.index).split('\n').length;
            offenders.push(`${path.relative(root, p)}:${line}`);
          }
        }
      }
    };
    walk(root);
    expect(offenders).toEqual([]);
  });
});
