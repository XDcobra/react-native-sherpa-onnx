import { runDownloadJobs } from '../downloadConcurrency';

it('drains active download jobs without starting more after a failure', async () => {
  const failure = new Error('transfer failed');
  let finishActiveJob!: () => void;
  const activeJob = new Promise<void>((resolve) => {
    finishActiveJob = resolve;
  });
  let activeJobFinished = false;
  const worker = jest.fn(async (index: number) => {
    if (index === 0) throw failure;
    await activeJob;
    activeJobFinished = true;
  });

  let rejected = false;
  const run = runDownloadJobs([0, 1, 2], 2, worker).catch((error) => {
    rejected = true;
    expect(activeJobFinished).toBe(true);
    return error;
  });
  await Promise.resolve();
  expect(rejected).toBe(false);
  finishActiveJob();
  await expect(run).resolves.toBe(failure);
  expect(worker.mock.calls).toEqual([[0], [1]]);
});

it('rejects an invalid public concurrency limit before starting', async () => {
  const worker = jest.fn();
  await expect(runDownloadJobs([0], NaN, worker)).rejects.toThrow(
    'DOWNLOAD_INVALID_ARGUMENT'
  );
  expect(worker).not.toHaveBeenCalled();
});
