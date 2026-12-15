/**
 * The shape tables of the init bridge options (initShapes.ts) mirror the `*InitBridgeOptions`
 * types of the TurboModule spec, and every builder that feeds one of them checks the shape. iOS
 * codegen drops a value of the wrong type without a trace, so the check lives in TypeScript.
 */
import * as fs from 'fs';
import * as path from 'path';
import * as shapes from '../initShapes';
import { buildTtsInitBridgeOptions } from '../../tts/ttsNativeBridge';

jest.mock('../../tts/customConfig', () => ({
  resolveTtsLexiconSources: jest.fn(async () => ''),
  resolveTtsCustomConfigPaths: jest.fn(async () => ({
    ttsModel: '/model.onnx',
    tokens: '/tokens.txt',
  })),
}));

const SRC = path.resolve(__dirname, '..', '..');

/** `FooInitBridgeOptions` -> `FOO_INIT_SHAPE` (the name rule of initShapes.ts). */
function shapeNameOf(typeName: string): string {
  return (
    typeName
      .replace('InitBridgeOptions', '')
      .replace(/([a-z])([A-Z])/g, '$1_$2')
      .toUpperCase() + '_INIT_SHAPE'
  );
}

function specTypes(): Record<string, Record<string, string>> {
  const spec = fs.readFileSync(path.join(SRC, 'NativeSherpaOnnx.ts'), 'utf8');
  const out: Record<string, Record<string, string>> = {};
  for (const m of spec.matchAll(
    /export type (\w+InitBridgeOptions) = \{([\s\S]*?)\n\};/g
  )) {
    const body = (m[2] ?? '')
      .replace(/\/\*[\s\S]*?\*\//g, '')
      .replace(/\/\/.*$/gm, '');
    const fields: Record<string, string> = {};
    for (const f of body.matchAll(/(\w+)\??:\s*([^;]+);/g)) {
      const kind = (f[2] ?? '').trim();
      fields[f[1] as string] = kind === 'Object' ? 'object' : kind;
    }
    out[m[1] as string] = fields;
  }
  return out;
}

describe('init bridge shape tables', () => {
  const types = specTypes();

  it('has a table for every init bridge options type of the spec, with the same keys and kinds', () => {
    const names = Object.keys(types);
    expect(names.length).toBeGreaterThanOrEqual(14);
    for (const name of names) {
      const table = (shapes as unknown as Record<string, unknown>)[
        shapeNameOf(name)
      ];
      expect({ name, table }).toEqual({
        name,
        table: types[name],
      });
    }
  });

  it('is applied by every init bridge builder', () => {
    const offenders: string[] = [];
    const walk = (dir: string) => {
      for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
        const full = path.join(dir, entry.name);
        if (entry.isDirectory()) {
          if (entry.name !== '__tests__') walk(full);
        } else if (/NativeBridge\.ts$/.test(entry.name)) {
          const text = fs.readFileSync(full, 'utf8');
          for (const m of text.matchAll(
            /export (?:async )?function (build\w*InitBridgeOptions)\(/g
          )) {
            const fn = m[1] as string;
            const start = text.indexOf(m[0]);
            const body = text.slice(start, text.indexOf('\n}\n', start));
            // The shared auto / custom builder applies the shape table itself.
            if (
              !body.includes('assertInitBridgeShape(') &&
              !/buildAutoCustomInitBridgeOptions<[^>]+>\([\s\S]*\bshape:/.test(
                body
              )
            )
              offenders.push(fn);
          }
        }
      }
    };
    walk(SRC);
    expect(offenders).toEqual([]);
  });

  it('rejects a value of the wrong type naming the key, before any native call', async () => {
    await expect(
      buildTtsInitBridgeOptions({
        initMode: 'custom',
        modelType: 'vits',
        customConfig: {
          ttsModel: { kind: 'fs', path: '/x.onnx' },
          tokens: { kind: 'fs', path: '/t.txt' },
        },
        numThreads: 'two',
      } as never)
    ).rejects.toMatchObject({
      code: 'TTS_INVALID_ARGUMENT',
      message: expect.stringContaining("'numThreads'"),
    });
  });

  it('leaves a value of the right type and unset values alone', () => {
    expect(
      shapes.assertInitBridgeShape(
        { numThreads: 2, debug: undefined, provider: null },
        shapes.TTS_INIT_SHAPE,
        'TTS_INVALID_ARGUMENT',
        'TTS init'
      )
    ).toEqual({ numThreads: 2, debug: undefined, provider: null });
  });
});

describe('shared auto / custom init builder', () => {
  it('checks its result against the shape table of the module', async () => {
    const { buildAutoCustomInitBridgeOptions } =
      jest.requireActual('../initBridge');
    await expect(
      buildAutoCustomInitBridgeOptions(
        {
          initMode: 'custom',
          modelType: 'x',
          customConfig: {},
          numThreads: 'two',
        },
        {
          resolveCustomPaths: async () => ({ model: '/m.onnx' }),
          shape: { numThreads: 'number' },
          errorCode: 'X_INVALID_ARGUMENT',
          label: 'x init',
        }
      )
    ).rejects.toMatchObject({
      code: 'X_INVALID_ARGUMENT',
      message: expect.stringContaining("'numThreads'"),
    });
  });

  it('keeps only the shared scalars that were given', () => {
    const { sharedInitBridgeFields } = jest.requireActual('../initBridge');
    expect(sharedInitBridgeFields({})).toEqual({});
    expect(
      sharedInitBridgeFields({ numThreads: 2, provider: 'cpu', debug: false })
    ).toEqual({ numThreads: 2, provider: 'cpu', debug: false });
  });
});
