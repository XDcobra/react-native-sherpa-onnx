/**
 * Jest factory for `src/detect/resolveModelInput`: the one `resolveFileSource(source, mode)`
 * dispatches to a per-mode mock (`detect` | `dir` | `file` | `files`), so a test configures each
 * mapping on its own and still asserts on it through `resolveModes`.
 *
 *   jest.mock('../../detect/resolveModelInput', () =>
 *     require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock({
 *       dir: jest.fn(async () => '/models/x'),
 *     })
 *   );
 */
type ResolveMode = 'detect' | 'dir' | 'file' | 'files';

export function createResolveFileSourceMock(
  modes: Partial<Record<ResolveMode, jest.Mock>>
): {
  resolveFileSource: jest.Mock;
  resolveModes: Record<ResolveMode, jest.Mock>;
} {
  const resolveModes = {} as Record<ResolveMode, jest.Mock>;
  for (const mode of ['detect', 'dir', 'file', 'files'] as const) {
    resolveModes[mode] =
      modes[mode] ??
      jest.fn(async () => {
        throw new Error(`resolveFileSource mode '${mode}' is not mocked`);
      });
  }
  const resolveFileSource = jest.fn((source: unknown, mode: ResolveMode) =>
    resolveModes[mode](source)
  );
  return { resolveFileSource, resolveModes };
}
