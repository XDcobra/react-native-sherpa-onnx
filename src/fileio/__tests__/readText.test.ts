jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    readText: jest.fn(),
  },
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { readText } from '../index';
import { FileIOErrorCode } from '../types';

const mockNative = SherpaOnnx as unknown as { readText: jest.Mock };

describe('readText', () => {
  beforeEach(() => {
    jest.clearAllMocks();
  });

  it('reads a file source as utf8 by default', async () => {
    mockNative.readText.mockResolvedValue('héllo 中文');
    const source = { kind: 'fs', path: '/data/index.json' } as const;
    await expect(readText(source)).resolves.toBe('héllo 中文');
    expect(mockNative.readText).toHaveBeenCalledWith(source, 'utf8');
  });

  it('forwards the encoding option', async () => {
    mockNative.readText.mockResolvedValue('x');
    await readText({ kind: 'fs', path: '/a' }, { encoding: 'utf8' });
    expect(mockNative.readText).toHaveBeenCalledWith(
      { kind: 'fs', path: '/a' },
      'utf8'
    );
  });

  it('rejects kind auto', async () => {
    await expect(
      readText({ kind: 'auto', tryOrder: ['fs'], path: 'x' } as any)
    ).rejects.toMatchObject({ code: FileIOErrorCode.INVALID_ARGUMENT });
    expect(mockNative.readText).not.toHaveBeenCalled();
  });

  it('passes native errors through', async () => {
    mockNative.readText.mockRejectedValue(
      Object.assign(new Error('missing'), { code: 'FILEIO_NOT_FOUND' })
    );
    await expect(readText({ kind: 'fs', path: '/none' })).rejects.toMatchObject(
      { code: 'FILEIO_NOT_FOUND' }
    );
  });
});
