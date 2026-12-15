import { getFSInfo } from '@dr.pogodin/react-native-fs';
import { checkDiskSpace } from '../validation';

jest.mock('@dr.pogodin/react-native-fs', () => ({ getFSInfo: jest.fn() }));

const fsInfo = jest.mocked(getFSInfo);

it('checks free space on the internal volume including the download buffer', async () => {
  fsInfo.mockResolvedValue({
    freeSpace: 119,
    totalSpace: 1000,
    freeSpaceEx: 1000,
    totalSpaceEx: 1000,
  });
  await expect(checkDiskSpace(100)).resolves.toMatchObject({
    success: false,
    error: 'DOWNLOAD_DISK_SPACE_INSUFFICIENT',
  });
  await expect(checkDiskSpace(99)).resolves.toMatchObject({ success: true });
});

it.each([NaN, Infinity, -1, undefined])(
  'warns and skips the check for an unavailable reading (%s)',
  async (freeSpace) => {
    if (freeSpace === undefined) {
      fsInfo.mockRejectedValueOnce(new Error('unavailable'));
    } else {
      fsInfo.mockResolvedValueOnce({
        freeSpace,
        totalSpace: 1000,
        freeSpaceEx: 1000,
        totalSpaceEx: 1000,
      });
    }
    const warn = jest.spyOn(console, 'warn').mockImplementation(() => {});
    try {
      await expect(checkDiskSpace(100)).resolves.toMatchObject({
        success: true,
      });
      expect(warn).toHaveBeenCalledTimes(1);
    } finally {
      warn.mockRestore();
    }
  }
);

it('treats a successful zero reading as full', async () => {
  fsInfo.mockResolvedValueOnce({
    freeSpace: 0,
    totalSpace: 1000,
    freeSpaceEx: 1000,
    totalSpaceEx: 1000,
  });
  await expect(checkDiskSpace(1)).resolves.toMatchObject({
    success: false,
    error: 'DOWNLOAD_DISK_SPACE_INSUFFICIENT',
  });
});
