jest.mock('../../imagebuffer', () => ({
  exportOfflineImageBufferFrame: jest.fn(),
  releaseOfflineImageBuffer: jest.fn(),
}));

jest.mock('react-native', () => {
  const listeners: Array<(event: unknown) => void> = [];
  const mockNative = {
    exportVideo: jest.fn(),
    cancelDecode: jest.fn(),
    configureCodecs: jest.fn(),
  };
  return {
    Platform: { OS: 'ios' },
    NativeModules: { SherpaOnnx: {} },
    NativeEventEmitter: class {
      addListener(
        event: string,
        cb: (event: unknown) => void
      ): { remove: () => void } {
        if (event === 'decodeProgress') listeners.push(cb);
        return {
          remove: () => {
            const i = listeners.indexOf(cb);
            if (i >= 0) listeners.splice(i, 1);
          },
        };
      }
    },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    __mockNative: mockNative,
    __emit: (event: unknown) => {
      for (const cb of listeners) cb(event);
    },
  };
});

import { exportVideo } from '../index';
import type { ExportVideoProgress } from '../types';

const OFF = 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';
const AUDIO = 'off_11111111-2222-3333-4444-555555555555';
const LIVE_AUDIO = 'live_11111111-2222-3333-4444-555555555555';
const dest = { kind: 'fs' as const, path: '/tmp/out.mp4' };
const png = { kind: 'fs' as const, path: '/tmp/caption.png' };

const rn = jest.requireMock('react-native') as {
  __mockNative: { exportVideo: jest.Mock };
  __emit: (event: unknown) => void;
};

function lastNativeOptions(): Record<string, unknown> {
  const calls = rn.__mockNative.exportVideo.mock.calls;
  return calls[calls.length - 1][3];
}

beforeEach(() => {
  rn.__mockNative.exportVideo.mockReset();
  rn.__mockNative.exportVideo.mockResolvedValue({
    outputKind: 'fs',
    outputPath: '/tmp/out.mp4',
  });
});

describe('exportVideo segments', () => {
  it('sends segments flattened in output order', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      segments: [
        { fromUs: 2_000_000, toUs: 3_000_000.7 },
        { fromUs: 0, toUs: 500_000 },
      ],
    });
    expect(lastNativeOptions().segments).toEqual([
      2_000_000, 3_000_000, 0, 0, 500_000, 0,
    ]);
  });

  it('sends blanks in place, anywhere and alone', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      segments: [
        { blankUs: 1_000_000.9 },
        { fromUs: 0, toUs: 500_000 },
        { blankUs: 250_000 },
        { fromUs: 2_000_000, toUs: 2_500_000 },
        { blankUs: 1 },
      ],
    });
    expect(lastNativeOptions().segments).toEqual([
      0, 0, 1_000_000, 0, 500_000, 0, 0, 0, 250_000, 2_000_000, 2_500_000, 0, 0,
      0, 1,
    ]);
    await exportVideo(OFF, dest, 'mp4', {
      audio: { source: 'none' },
      segments: [{ blankUs: 3_000_000 }],
    });
    expect(lastNativeOptions().segments).toEqual([0, 0, 3_000_000]);
  });

  it('rejects zero, negative, non-finite and mixed blanks', async () => {
    for (const segments of [
      [{ blankUs: 0 }],
      [{ blankUs: 0.5 }],
      [{ blankUs: -1_000 }],
      [{ blankUs: Number.NaN }],
      [{ blankUs: Number.POSITIVE_INFINITY }],
      [{ fromUs: 0, toUs: 10 }, { blankUs: -1 }],
      [{ blankUs: 10, fromUs: 0, toUs: 10 }],
      [null],
    ]) {
      await expect(
        exportVideo(OFF, dest, 'mp4', { segments: segments as never })
      ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT/);
    }
    expect(rn.__mockNative.exportVideo).not.toHaveBeenCalled();
  });

  it('rejects empty, inverted and negative segments', async () => {
    for (const segments of [
      [],
      [{ fromUs: 5, toUs: 5 }],
      [{ fromUs: -1, toUs: 5 }],
      [{ fromUs: 0, toUs: Number.NaN }],
    ]) {
      await expect(exportVideo(OFF, dest, 'mp4', { segments })).rejects.toThrow(
        /VIDEO_INVALID_ARGUMENT/
      );
    }
    expect(rn.__mockNative.exportVideo).not.toHaveBeenCalled();
  });

  it('rejects segments together with fromUs/toUs', async () => {
    await expect(
      exportVideo(OFF, dest, 'mp4', {
        fromUs: 0,
        segments: [{ fromUs: 0, toUs: 10 }],
      })
    ).rejects.toThrow(/either segments or fromUs/);
  });

  it('omits segments when not given', async () => {
    await exportVideo(OFF, dest, 'mp4');
    expect(lastNativeOptions().segments).toBeUndefined();
  });
});

describe('exportVideo audio', () => {
  it('defaults to the clip track', async () => {
    await exportVideo(OFF, dest, 'mp4');
    expect(lastNativeOptions()).toEqual(
      expect.objectContaining({
        audioSource: 'track',
        audioBufferId: undefined,
      })
    );
  });

  it('maps the deprecated includeAudio: false to none', async () => {
    await exportVideo(OFF, dest, 'mp4', { includeAudio: false });
    expect(lastNativeOptions().audioSource).toBe('none');
  });

  it('passes an offline AudioBuffer id (string or ref)', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      audio: { source: 'buffer', buffer: AUDIO as never },
    });
    expect(lastNativeOptions()).toEqual(
      expect.objectContaining({ audioSource: 'buffer', audioBufferId: AUDIO })
    );
    await exportVideo(OFF, dest, 'mp4', {
      audio: {
        source: 'buffer',
        buffer: {
          bufferId: AUDIO,
          info: { bufferId: AUDIO, kind: 'offlinePcmBuffer' },
        } as never,
      },
    });
    expect(lastNativeOptions().audioBufferId).toBe(AUDIO);
  });

  it('rejects a live buffer, a bad source and a contradiction', async () => {
    await expect(
      exportVideo(OFF, dest, 'mp4', {
        audio: { source: 'buffer', buffer: LIVE_AUDIO as never },
      })
    ).rejects.toThrow(/offline AudioBuffer/);
    await expect(
      exportVideo(OFF, dest, 'mp4', { audio: { source: 'mic' } as never })
    ).rejects.toThrow(/audio.source/);
    await expect(
      exportVideo(OFF, dest, 'mp4', {
        includeAudio: false,
        audio: { source: 'track' },
      })
    ).rejects.toThrow(/contradicts/);
    expect(rn.__mockNative.exportVideo).not.toHaveBeenCalled();
  });
});

describe('exportVideo overlays', () => {
  it('sends overlays with default opacity', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      overlays: [
        {
          image: png,
          fromUs: 1_000_000,
          toUs: 2_500_000,
          x: 0.1,
          y: 0.8,
          w: 0.8,
          h: 0.1,
        },
      ],
    });
    expect(lastNativeOptions().overlays).toEqual([
      {
        image: png,
        fromUs: 1_000_000,
        toUs: 2_500_000,
        x: 0.1,
        y: 0.8,
        w: 0.8,
        h: 0.1,
        opacity: 1,
      },
    ]);
  });

  it('rejects bad overlays before calling native', async () => {
    const ok = { image: png, fromUs: 0, toUs: 10, x: 0, y: 0, w: 1, h: 1 };
    for (const o of [
      { ...ok, image: undefined },
      { ...ok, toUs: 0 },
      { ...ok, x: 1.2 },
      { ...ok, w: 0 },
      { ...ok, opacity: 2 },
      { ...ok, image: { kind: 'contentUri', uri: 'content://x' } },
    ]) {
      await expect(
        exportVideo(OFF, dest, 'mp4', { overlays: [o as never] })
      ).rejects.toThrow();
    }
    expect(rn.__mockNative.exportVideo).not.toHaveBeenCalled();
  });
});

describe('exportVideo progress', () => {
  it('forwards percent, encodedUs and phase of its own operation', async () => {
    rn.__mockNative.exportVideo.mockImplementation(
      async (
        _id: string,
        _d: unknown,
        _f: string,
        opts: { operationId: string }
      ) => {
        rn.__emit({ operationId: 'other', percent: 50, encodedUs: 1 });
        rn.__emit({
          operationId: opts.operationId,
          percent: 3,
          encodedUs: 0,
          phase: 'audio',
        });
        rn.__emit({
          operationId: opts.operationId,
          percent: 40,
          encodedUs: 400,
          phase: 'video',
        });
        rn.__emit({
          operationId: opts.operationId,
          percent: 100,
          encodedUs: 1000,
          phase: 'finishing',
        });
        rn.__emit({ operationId: opts.operationId, percent: 7, encodedUs: 7 });
        return { outputKind: 'fs', outputPath: '/tmp/out.mp4' };
      }
    );
    const events: ExportVideoProgress[] = [];
    await exportVideo(OFF, dest, 'mp4', { onProgress: (e) => events.push(e) });
    expect(events).toEqual([
      { percent: 3, encodedUs: 0, phase: 'audio' },
      { percent: 40, encodedUs: 400, phase: 'video' },
      { percent: 100, encodedUs: 1000, phase: 'finishing' },
      { percent: 7, encodedUs: 7, phase: 'video' },
    ]);
  });
});

describe('exportVideo textTracks', () => {
  const cues = [
    { fromUs: 100_000, toUs: 400_000, text: 'Hallo' },
    { fromUs: 500_000, toUs: 900_000, text: 'Zeile 1\nZeile 2' },
  ];

  it('flattens tracks with the container default codec', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      textTracks: [{ cues, language: 'deu', title: 'Deutsch', default: true }],
    });
    expect(lastNativeOptions().textTracks).toEqual([
      {
        codec: 'mov_text',
        language: 'deu',
        title: 'Deutsch',
        isDefault: true,
        times: [100_000, 400_000, 500_000, 900_000],
        texts: ['Hallo', 'Zeile 1\nZeile 2'],
      },
    ]);
  });

  it('uses subrip in mkv and webvtt in webm, allows ass in mkv', async () => {
    await exportVideo(OFF, dest, 'mkv', {
      textTracks: [{ cues }, { cues, codec: 'ass' }],
    });
    expect(
      (lastNativeOptions().textTracks as Array<{ codec: string }>).map(
        (t) => t.codec
      )
    ).toEqual(['subrip', 'ass']);
    await exportVideo(OFF, dest, 'webm', { textTracks: [{ cues }] });
    expect(
      (lastNativeOptions().textTracks as Array<{ codec: string }>)[0]!.codec
    ).toBe('webvtt');
  });

  it('rejects bad tracks before calling native', async () => {
    const bad: Array<[string, unknown]> = [
      ['mp4', [{ cues, codec: 'subrip' }]],
      ['webm', [{ cues, codec: 'ass' }]],
      ['mp4', [{ cues: [] }]],
      ['mp4', [{ cues, language: 'de' }]],
      ['mp4', [{ cues: [{ fromUs: 5, toUs: 5, text: 'x' }] }]],
      ['mp4', [{ cues: [{ fromUs: 0, toUs: 5 }] }]],
      [
        'mp4',
        [
          { cues, default: true },
          { cues, default: true },
        ],
      ],
    ];
    for (const [format, textTracks] of bad) {
      await expect(
        exportVideo(OFF, dest, format as 'mp4', {
          textTracks: textTracks as never,
        })
      ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT/);
    }
    expect(rn.__mockNative.exportVideo).not.toHaveBeenCalled();
  });
});

describe('exportVideo texts', () => {
  const caption = {
    text: 'Hello world',
    fromUs: 1_000_000.9,
    toUs: 2_500_000,
    style: { size: 0.06, color: '#ffffff', box: { color: '#000000a0' } },
    words: [
      { fromUs: 1_000_000, toUs: 1_700_000.5 },
      { fromUs: 1_700_000, toUs: 2_500_000 },
    ],
    highlight: { color: '#30d158' },
  };

  it('sends texts as described, with integer times', async () => {
    await exportVideo(OFF, dest, 'mp4', { texts: [caption] });
    const sent = lastNativeOptions().texts as Array<Record<string, unknown>>;
    expect(sent).toHaveLength(1);
    expect(sent[0]!).toMatchObject({
      text: 'Hello world',
      fromUs: 1_000_000,
      toUs: 2_500_000,
      style: caption.style,
      highlight: caption.highlight,
    });
    expect(sent[0]!.words).toEqual([
      { fromUs: 1_000_000, toUs: 1_700_000 },
      { fromUs: 1_700_000, toUs: 2_500_000 },
    ]);
  });

  it('sends nothing when there are no texts', async () => {
    await exportVideo(OFF, dest, 'mp4', {});
    expect(lastNativeOptions().texts).toBeUndefined();
  });

  it('rejects bad texts before calling native', async () => {
    for (const t of [
      { ...caption, text: '' },
      { ...caption, text: 42 },
      { ...caption, toUs: 0 },
      { ...caption, fromUs: Number.NaN },
      { ...caption, words: 'a' },
      { ...caption, words: [{ fromUs: 5, toUs: 1 }] },
      { ...caption, style: { fontFile: 'x.ttf' } },
    ]) {
      await expect(
        exportVideo(OFF, dest, 'mp4', { texts: [t as never] })
      ).rejects.toThrow('VIDEO_INVALID_ARGUMENT');
    }
    await expect(
      exportVideo(OFF, dest, 'mp4', { texts: {} as never })
    ).rejects.toThrow('texts must be an array');
    expect(rn.__mockNative.exportVideo).not.toHaveBeenCalled();
  });
});
