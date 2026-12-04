jest.mock('@dr.pogodin/react-native-fs', () => ({
  DocumentDirectoryPath: '/mock/docs',
  exists: jest.fn(async () => false),
  mkdir: jest.fn(async () => {}),
}));

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    readText: jest.fn(async () => {
      throw Object.assign(new Error('not found'), { code: 'FILEIO_NOT_FOUND' });
    }),
    saveText: jest.fn(async (_t: string, d: { path: string }) => ({
      outputKind: 'fs',
      outputPath: d.path,
    })),
  },
}));

jest.mock('../../detect', () => ({
  detectModelsBatch: jest.fn(async () => []),
  detectModelResultMatchesCategory: jest.fn(() => true),
}));

import { refreshModels } from '../registry';
import { registerSource, unregisterSource } from '../sources';
import type { SourceProvider } from '../sources';
import { ModelCategory } from '../types';

const SOURCE_ID = 'digest_test_source';
const FRESH = 'a1'.repeat(32);
const STALE = 'b2'.repeat(32);
const LISTED = 'c3'.repeat(32);

function entry(id: string, sha256?: string) {
  return {
    id,
    displayName: id,
    category: ModelCategory.Stt,
    layout: {
      kind: 'archive' as const,
      format: 'tar.bz2' as const,
      extract: true,
    },
    assets: [
      {
        relativePath: `${id}.tar.bz2`,
        url: `https://example.invalid/${id}.tar.bz2`,
        bytes: 1,
        ...(sha256 ? { sha256 } : {}),
      },
    ],
    bytes: 1,
  };
}

let checksumCalls = 0;
let checksumFile = new Map<string, string>();

const provider: SourceProvider = {
  id: SOURCE_ID,
  label: 'Digest test',
  supportsCategory: (category) => category === ModelCategory.Stt,
  listModels: async () => [
    entry('replaced', FRESH.toUpperCase()),
    entry('old-upload'),
  ],
  getChecksums: async () => {
    checksumCalls += 1;
    return checksumFile;
  },
};

describe('refreshModels — digest precedence', () => {
  beforeAll(() => registerSource(provider));
  afterAll(() => unregisterSource(SOURCE_ID));
  beforeEach(() => {
    checksumCalls = 0;
    checksumFile = new Map([
      ['replaced.tar.bz2', STALE],
      ['old-upload.tar.bz2', LISTED],
    ]);
  });

  it('prefers the digest the source lists over a stale checksum.txt entry', async () => {
    const models = await refreshModels(ModelCategory.Stt, {
      source: SOURCE_ID,
      forceRefresh: true,
    });
    expect(models.find((m) => m.id === 'replaced')?.sha256).toBe(FRESH);
  });

  it('falls back to checksum.txt for assets without a digest', async () => {
    const models = await refreshModels(ModelCategory.Stt, {
      source: SOURCE_ID,
      forceRefresh: true,
    });
    expect(models.find((m) => m.id === 'old-upload')?.sha256).toBe(LISTED);
  });

  it('reloads checksum.txt on a forced refresh instead of reusing the in-memory copy', async () => {
    await refreshModels(ModelCategory.Stt, {
      source: SOURCE_ID,
      forceRefresh: true,
    });
    checksumFile = new Map([['old-upload.tar.bz2', FRESH]]);
    const models = await refreshModels(ModelCategory.Stt, {
      source: SOURCE_ID,
      forceRefresh: true,
    });
    expect(checksumCalls).toBe(2);
    expect(models.find((m) => m.id === 'old-upload')?.sha256).toBe(FRESH);
  });
});
