jest.mock('../../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {},
}));

const mockHints = new Map<string, { modelType: string; languages: string[] }>();

jest.mock('../../catalogHints', () => {
  const actual = jest.requireActual('../../catalogHints');
  return {
    ...actual,
    buildCatalogHintsMap: jest.fn(async (_category: unknown, ids: string[]) => {
      const out = new Map();
      for (const id of ids) {
        const hint = mockHints.get(id);
        if (hint) {
          out.set(id, {
            ...hint,
            quantization: 'unknown',
            sizeTier: 'unknown',
            isStreaming: false,
          });
        }
      }
      return out;
    }),
  };
});

import { ModelCategory } from '../../types';
import { buildSourceModelsFromGithubReleaseAssets } from '../github-common';
import {
  getSupplementCandidates,
  isEnglishLexiconNeeded,
} from '../supplement-rules';

const LEXICON_DIGEST = `sha256:${'ab'.repeat(32)}`;

function releaseAsset(name: string, size: number, digest?: string) {
  return {
    name,
    size,
    browser_download_url: `https://example.invalid/tts-models/${name}`,
    ...(digest ? { digest } : {}),
  };
}

describe('getSupplementCandidates', () => {
  it.each([
    ['zipvoice', ['zh', 'en']],
    ['kokoro', ['en']],
    ['kitten', ['en']],
    ['matcha', ['en-US']],
    ['vits', ['en_GB']],
  ])('lists the English lexicon for %s %j', (type, langs) => {
    expect(getSupplementCandidates(ModelCategory.Tts, type, langs)).toEqual([
      'lexicon-en-us.txt',
    ]);
  });

  it.each([
    // One-lexicon types for several languages ship their own lexicons.
    ['kokoro', ['en', 'zh', 'ja']],
    ['matcha', ['zh', 'en']],
    // Not English.
    ['vits', ['de']],
    ['zipvoice', ['zh']],
    // No lexicon frontend.
    ['supertonic', ['en']],
    ['pocket', ['en']],
  ])('lists nothing for %s %j', (type, langs) => {
    expect(getSupplementCandidates(ModelCategory.Tts, type, langs)).toEqual([]);
  });

  it('lists nothing without a detected type or outside TTS', () => {
    expect(
      getSupplementCandidates(ModelCategory.Tts, undefined, ['en'])
    ).toEqual([]);
    expect(getSupplementCandidates(ModelCategory.Stt, 'vits', ['en'])).toEqual(
      []
    );
  });
});

describe('isEnglishLexiconNeeded (files of the extracted pack)', () => {
  const ESPEAK = 'espeak-ng-data';
  it.each([
    // ZipVoice zh-en: Chinese lexicon only.
    ['zipvoice', ['zh', 'en'], ['lexicon.txt', 'tokens.txt', ESPEAK]],
    // Built for espeak-ng, no lexicon: Kokoro EN v0.19, Kitten, Matcha EN, Piper EN.
    ['kokoro', ['en'], ['model.onnx', 'voices.bin', 'tokens.txt', ESPEAK]],
    ['kitten', ['en'], ['model.fp16.onnx', 'voices.bin', 'tokens.txt', ESPEAK]],
    ['matcha', ['en'], ['model-steps-3.onnx', 'tokens.txt', ESPEAK]],
    ['vits', ['en'], ['en_US-lessac-medium.onnx', 'tokens.txt', ESPEAK]],
  ])('fetches it for %s %j with %j', (type, langs, names) => {
    expect(
      isEnglishLexiconNeeded({
        modelType: type,
        languages: langs,
        entryNames: names,
      })
    ).toBe(true);
  });

  it.each([
    // ZipVoice that already has an English lexicon.
    ['zipvoice', ['zh', 'en'], ['lexicon.txt', 'lexicon-en-us.txt']],
    // Kokoro multi-lang ships its own lexicons; a second one could change its pick.
    ['kokoro', ['en'], ['lexicon-us-en.txt', 'lexicon-zh.txt', ESPEAK]],
    // Ships its own lexicon.txt (vits-ljs).
    ['vits', ['en'], ['model.onnx', 'lexicon.txt', 'tokens.txt']],
    // Reads characters (Coqui): no espeak-ng-data.
    ['vits', ['en'], ['model.onnx', 'tokens.txt']],
    // Not English.
    ['vits', ['de'], ['de_DE-thorsten-medium.onnx', 'tokens.txt', ESPEAK]],
    // No lexicon frontend.
    ['supertonic', ['en'], ['tts.json', ESPEAK]],
  ])('leaves it out for %s %j with %j', (type, langs, names) => {
    expect(
      isEnglishLexiconNeeded({
        modelType: type,
        languages: langs,
        entryNames: names,
      })
    ).toBe(false);
  });
});

describe('buildSourceModelsFromGithubReleaseAssets — supplements', () => {
  beforeEach(() => {
    mockHints.clear();
    mockHints.set('sherpa-onnx-zipvoice-distill-int8-zh-en-emilia', {
      modelType: 'zipvoice',
      languages: ['zh', 'en'],
    });
    mockHints.set('kokoro-multi-lang-v1_0', {
      modelType: 'kokoro',
      languages: ['en', 'zh'],
    });
    mockHints.set('vits-piper-en_US-lessac-medium', {
      modelType: 'vits',
      languages: ['en'],
    });
  });

  it('attaches the lexicon from the same release and counts it in bytes', async () => {
    const models = await buildSourceModelsFromGithubReleaseAssets(
      ModelCategory.Tts,
      [
        releaseAsset(
          'sherpa-onnx-zipvoice-distill-int8-zh-en-emilia.tar.bz2',
          1000
        ),
        releaseAsset('kokoro-multi-lang-v1_0.tar.bz2', 2000),
        releaseAsset('lexicon-en-us.txt', 30, LEXICON_DIGEST),
      ]
    );

    // The lexicon itself is not a model.
    expect(models.map((m) => m.id)).toEqual([
      'sherpa-onnx-zipvoice-distill-int8-zh-en-emilia',
      'kokoro-multi-lang-v1_0',
    ]);

    const zipvoice = models[0];
    expect(zipvoice?.supplements).toEqual([
      {
        relativePath: 'lexicon-en-us.txt',
        url: 'https://example.invalid/tts-models/lexicon-en-us.txt',
        bytes: 30,
        sha256: 'ab'.repeat(32),
      },
    ]);
    expect(zipvoice?.bytes).toBe(1030);
    // The archive stays the only asset.
    expect(zipvoice?.assets).toHaveLength(1);
    expect(zipvoice?.assets[0]?.bytes).toBe(1000);

    const kokoro = models[1];
    expect(kokoro?.supplements).toBeUndefined();
    expect(kokoro?.bytes).toBe(2000);
  });

  it('attaches nothing when the release does not publish the file', async () => {
    const models = await buildSourceModelsFromGithubReleaseAssets(
      ModelCategory.Tts,
      [releaseAsset('vits-piper-en_US-lessac-medium.tar.bz2', 500)]
    );

    expect(models[0]?.supplements).toBeUndefined();
    expect(models[0]?.bytes).toBe(500);
  });
});
