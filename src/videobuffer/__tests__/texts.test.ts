jest.mock('react-native', () => ({
  Platform: { OS: 'ios' },
  NativeModules: { SherpaOnnx: {} },
  TurboModuleRegistry: { getEnforcing: () => ({}) },
}));

import { normalizeVideoTexts, videoTextsToJson } from '../texts';
import type { VideoText } from '../texts';

const base: VideoText = { text: 'Hi', fromUs: 0, toUs: 1000 };

describe('normalizeVideoTexts', () => {
  it('passes undefined through and checks the shape', () => {
    expect(normalizeVideoTexts(undefined)).toBeUndefined();
    expect(() => normalizeVideoTexts({} as never)).toThrow('must be an array');
    expect(() => normalizeVideoTexts([null as never])).toThrow('texts[0]');
    expect(() => normalizeVideoTexts([{ ...base, text: '' }])).toThrow(
      'texts[0].text'
    );
    expect(() => normalizeVideoTexts([{ ...base, toUs: 0 }])).toThrow(
      'fromUs < toUs'
    );
  });

  it('truncates times and keeps the rest', () => {
    const out = normalizeVideoTexts([
      {
        ...base,
        fromUs: 10.9,
        toUs: 99.9,
        words: [{ fromUs: 10.2, toUs: 50.8, utf16Start: 0, utf16End: 2 }],
      },
    ]);
    expect(out?.[0]).toMatchObject({ fromUs: 10, toUs: 99 });
    expect(out?.[0]?.words).toEqual([
      { fromUs: 10, toUs: 50, utf16Start: 0, utf16End: 2 },
    ]);
  });

  it('wants { kind: fs } font files for the preview and any local source for the export', () => {
    const app = {
      kind: 'app' as const,
      base: 'documents' as never,
      path: 'f.ttf',
    };
    expect(() =>
      normalizeVideoTexts([{ ...base, style: { fontFile: app } }], 'texts', {
        fontFileKind: 'fs',
      })
    ).toThrow("{ kind: 'fs', path }");
    expect(() =>
      normalizeVideoTexts([
        { ...base, style: { fontFile: { kind: 'fs', path: '/f.ttf' } } },
      ])
    ).not.toThrow();
  });
});

describe('videoTextsToJson', () => {
  it('is undefined without texts and resolves fs font files to paths', () => {
    expect(videoTextsToJson(undefined)).toBeUndefined();
    expect(videoTextsToJson([])).toBeUndefined();
    const json = videoTextsToJson([
      {
        ...base,
        style: { size: 0.07, fontFile: { kind: 'fs', path: '/fonts/a.ttf' } },
      },
    ]);
    expect(JSON.parse(json as string)).toEqual([
      {
        text: 'Hi',
        fromUs: 0,
        toUs: 1000,
        style: { size: 0.07, fontFile: '/fonts/a.ttf' },
      },
    ]);
  });
});
