import { sdkError } from '../sdkError';
import { DownloadTaskErrorCode } from './sources/errors';

/** Run download jobs for asset indices with a bounded worker pool. */
export async function runAssetIndicesWithConcurrency(
  indices: readonly number[],
  limit: number,
  worker: (index: number) => Promise<void>,
  keepScheduling?: () => boolean
): Promise<void> {
  if (indices.length === 0) {
    return;
  }

  let cursor = 0;
  const poolSize = Math.max(1, Math.min(limit, indices.length));

  await Promise.all(
    Array.from({ length: poolSize }, async () => {
      while (!keepScheduling || keepScheduling()) {
        const position = cursor;
        cursor += 1;
        if (position >= indices.length) {
          break;
        }
        const index = indices[position];
        if (index === undefined) {
          continue;
        }
        await worker(index);
      }
    })
  );
}

/** Run app-owned downloads with bounded parallelism and drain in-flight work on failure. */
export async function runDownloadJobs(
  indices: readonly number[],
  limit: number,
  worker: (index: number) => Promise<void>
): Promise<void> {
  if (!Number.isSafeInteger(limit) || limit < 1) {
    throw sdkError(
      DownloadTaskErrorCode.INVALID_ARGUMENT,
      'Download concurrency must be a positive safe integer.'
    );
  }

  let failure: { error: unknown } | undefined;
  await runAssetIndicesWithConcurrency(
    indices,
    limit,
    async (index) => {
      try {
        await worker(index);
      } catch (error) {
        failure ??= { error };
      }
    },
    () => failure === undefined
  );
  if (failure) throw failure.error;
}
