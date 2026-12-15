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

it('assumes zero available bytes if the filesystem query rejects', async () => {
  fsInfo.mockRejectedValue(new Error('unavailable'));
  const warn = jest.spyOn(console, 'warn').mockImplementation(() => {});
  try {
    await expect(checkDiskSpace(1)).resolves.toMatchObject({
      success: false,
      error: 'DOWNLOAD_DISK_SPACE_INSUFFICIENT',
    });
    await expect(checkDiskSpace(0)).resolves.toMatchObject({ success: true });
    expect(warn).toHaveBeenCalled();
  } finally {
    warn.mockRestore();
  }
});

it('rejects an invalid free-space reading', async () => {
  fsInfo.mockResolvedValue({
    freeSpace: NaN,
    totalSpace: 1000,
    freeSpaceEx: 1000,
    totalSpaceEx: 1000,
  });
  await expect(checkDiskSpace(100)).resolves.toMatchObject({
    success: false,
    error: 'DOWNLOAD_DISK_SPACE_INSUFFICIENT',
  });
});
