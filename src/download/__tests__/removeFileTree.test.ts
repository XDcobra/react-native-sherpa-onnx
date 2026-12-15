/**
 * Every delete of the SDK goes through the one native no-follow delete (`removeFileTree`): a
 * JS-side recursive delete (react-native-fs `unlink`, readDir + isDirectory) follows a symbolic
 * link into a directory outside the model tree on Android.
 */
import * as fs from 'fs';
import * as path from 'path';
import SherpaOnnx from '../../NativeSherpaOnnx';
import { removeFileTree } from '../removeFileTree';
import { removeDirectoryRecursive } from '../validation';

const SRC = path.resolve(__dirname, '..', '..');

function sources(dir: string, out: string[] = []): string[] {
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = path.join(dir, e.name);
    if (e.isDirectory()) {
      if (e.name !== '__tests__') sources(p, out);
    } else if (/\.tsx?$/.test(e.name)) {
      out.push(p);
    }
  }
  return out;
}

describe('removeFileTree', () => {
  const native = SherpaOnnx as unknown as { removeFileTree: jest.Mock };

  beforeEach(() =>
    native.removeFileTree.mockReset().mockResolvedValue(undefined)
  );

  it('is one native call per delete', async () => {
    await removeFileTree('/models/stt/m');
    expect(native.removeFileTree).toHaveBeenCalledTimes(1);
    expect(native.removeFileTree).toHaveBeenCalledWith('/models/stt/m');
  });

  it('refuses a path with a NUL character before the native call', async () => {
    await expect(removeFileTree('/models/stt/m\0/../..')).rejects.toMatchObject(
      {
        code: 'FILEIO_INVALID_ARGUMENT',
      }
    );
    expect(native.removeFileTree).not.toHaveBeenCalled();
  });

  it('passes a native failure on', async () => {
    native.removeFileTree.mockRejectedValueOnce(
      Object.assign(new Error('denied'), { code: 'FILEIO_PERMISSION_DENIED' })
    );
    await expect(removeFileTree('/x')).rejects.toMatchObject({
      code: 'FILEIO_PERMISSION_DENIED',
    });
  });

  it('backs removeDirectoryRecursive with one call and keeps it best-effort', async () => {
    native.removeFileTree.mockRejectedValueOnce(new Error('busy'));
    await expect(removeDirectoryRecursive('/tmp/dir')).resolves.toBeUndefined();
    expect(native.removeFileTree).toHaveBeenCalledTimes(1);
    expect(native.removeFileTree).toHaveBeenCalledWith('/tmp/dir');
  });

  it('is the only delete in the SDK sources (no react-native-fs unlink)', () => {
    const offenders = sources(SRC).filter((f) => {
      const src = fs.readFileSync(f, 'utf8');
      const rnfsImport =
        /import\s*\{([^}]*)\}\s*from\s*'@dr\.pogodin\/react-native-fs'/g;
      for (const m of src.matchAll(rnfsImport)) {
        if (/\bunlink\b/.test(m[1] ?? '')) return true;
      }
      return /\bRNFS\.unlink\b|\bfs\.unlink\b/.test(src);
    });
    expect(offenders.map((f) => path.relative(SRC, f))).toEqual([]);
  });
});
