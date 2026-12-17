jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    createPcmPlayer: jest.fn(),
    resumePcmPlayer: jest.fn(),
    destroyPcmPlayer: jest.fn(),
    seekPcmPlayer: jest.fn(),
    restartPcmPlayer: jest.fn(),
    getPcmPlayerStatus: jest.fn(),
  },
}));

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((buffer: unknown) =>
    typeof buffer === 'string' ? buffer : (buffer as { id: string }).id
  ),
}));

const mockRemove = jest.fn();
const mockAddListener = jest.fn(
  (_eventName: string, _handler: (event: unknown) => void) => ({
    remove: mockRemove,
  })
);

jest.mock('react-native', () => ({
  NativeEventEmitter: jest.fn().mockImplementation(() => ({
    addListener: mockAddListener,
  })),
  NativeModules: {
    SherpaOnnx: {},
  },
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createPcmPlayer } from '../index';

const mockNative = SherpaOnnx as unknown as {
  createPcmPlayer: jest.Mock;
  resumePcmPlayer: jest.Mock;
  destroyPcmPlayer: jest.Mock;
  seekPcmPlayer: jest.Mock;
  restartPcmPlayer: jest.Mock;
  getPcmPlayerStatus: jest.Mock;
};

const BUFFER_ID = 'off_00000000-0000-0000-0000-000000000001';

describe('createPcmPlayer start options', () => {
  beforeEach(() => {
    mockNative.createPcmPlayer.mockReset().mockResolvedValue(undefined);
    mockNative.resumePcmPlayer.mockReset().mockResolvedValue(undefined);
    mockNative.destroyPcmPlayer.mockReset().mockResolvedValue(undefined);
    mockAddListener.mockClear();
    mockRemove.mockClear();
  });

  test('defaults: no start position (-1) and autoplay on', async () => {
    const player = await createPcmPlayer(BUFFER_ID);
    expect(mockNative.createPcmPlayer).toHaveBeenCalledWith(
      player.playerId,
      BUFFER_ID,
      1.0,
      -1,
      true
    );
  });

  test('passes startAtUs and autoplay: false to native', async () => {
    const player = await createPcmPlayer(BUFFER_ID, {
      volume: 0.5,
      startAtUs: 1_250_000,
      autoplay: false,
    });
    expect(mockNative.createPcmPlayer).toHaveBeenCalledWith(
      player.playerId,
      BUFFER_ID,
      0.5,
      1_250_000,
      false
    );

    await player.resume();
    expect(mockNative.resumePcmPlayer).toHaveBeenCalledWith(player.playerId);
  });

  test('startAtUs: 0 is passed as an explicit start position', async () => {
    await createPcmPlayer(BUFFER_ID, { startAtUs: 0 });
    const args = mockNative.createPcmPlayer.mock.calls[0];
    expect(args[3]).toBe(0);
    expect(args[4]).toBe(true);
  });

  test('autoplay: true with startAtUs keeps autoplay on', async () => {
    await createPcmPlayer(BUFFER_ID, { startAtUs: 500_000, autoplay: true });
    const args = mockNative.createPcmPlayer.mock.calls[0];
    expect(args[3]).toBe(500_000);
    expect(args[4]).toBe(true);
  });

  test.each([
    ['negative', -1],
    ['NaN', Number.NaN],
    ['Infinity', Number.POSITIVE_INFINITY],
    ['a string', '100' as unknown as number],
  ])('rejects startAtUs that is %s', async (_label, startAtUs) => {
    await expect(
      createPcmPlayer(BUFFER_ID, {
        startAtUs,
        onEnded: jest.fn(),
        onPosition: jest.fn(),
      })
    ).rejects.toMatchObject({ code: 'PCM_PLAYER_INVALID_CONFIG' });
    expect(mockNative.createPcmPlayer).not.toHaveBeenCalled();
    expect(mockAddListener).not.toHaveBeenCalled();
  });

  test('rejects a non-boolean autoplay', async () => {
    await expect(
      createPcmPlayer(BUFFER_ID, {
        autoplay: 'no' as unknown as boolean,
        onEnded: jest.fn(),
      })
    ).rejects.toMatchObject({ code: 'PCM_PLAYER_INVALID_CONFIG' });
    expect(mockNative.createPcmPlayer).not.toHaveBeenCalled();
    expect(mockAddListener).not.toHaveBeenCalled();
  });

  test('subscribes listeners before native create and removes them when it fails', async () => {
    mockNative.createPcmPlayer.mockImplementation(async () => {
      expect(mockAddListener).toHaveBeenCalledTimes(2);
      throw Object.assign(new Error('boom'), { code: 'PCM_PLAYER_FAILED' });
    });
    await expect(
      createPcmPlayer(BUFFER_ID, {
        startAtUs: 2_000_000,
        autoplay: false,
        onEnded: jest.fn(),
        onPosition: jest.fn(),
      })
    ).rejects.toMatchObject({ code: 'PCM_PLAYER_FAILED' });
    expect(mockRemove).toHaveBeenCalledTimes(2);
  });

  test('onPosition forwards the native position for its own player only', async () => {
    const onPosition = jest.fn();
    const player = await createPcmPlayer(BUFFER_ID, {
      startAtUs: 3_000_000,
      onPosition,
    });
    const positionCall = mockAddListener.mock.calls.find(
      ([name]) => name === 'pcmPlayerPosition'
    );
    expect(positionCall).toBeDefined();
    const handler = positionCall![1];
    handler({ playerId: 'other', bufferId: BUFFER_ID, positionUs: 0 });
    handler({
      playerId: player.playerId,
      bufferId: BUFFER_ID,
      positionUs: 3_000_000,
    });
    expect(onPosition).toHaveBeenCalledTimes(1);
    expect(onPosition).toHaveBeenCalledWith({
      playerId: player.playerId,
      bufferId: BUFFER_ID,
      positionUs: 3_000_000,
    });
  });
});

describe('PcmPlayer seek, status and destroy', () => {
  beforeEach(() => {
    mockNative.createPcmPlayer.mockReset().mockResolvedValue(undefined);
    mockNative.destroyPcmPlayer.mockReset().mockResolvedValue(undefined);
    mockNative.seekPcmPlayer.mockReset().mockResolvedValue(undefined);
    mockNative.restartPcmPlayer.mockReset().mockResolvedValue(undefined);
    mockNative.resumePcmPlayer.mockReset().mockResolvedValue(undefined);
    mockNative.getPcmPlayerStatus.mockReset();
  });

  test('restart is one native call: the native side seeks and plays, whatever the state', async () => {
    const player = await createPcmPlayer(BUFFER_ID);
    await player.restart();
    expect(mockNative.restartPcmPlayer).toHaveBeenCalledWith(player.playerId);
    expect(mockNative.seekPcmPlayer).not.toHaveBeenCalled();
    expect(mockNative.resumePcmPlayer).not.toHaveBeenCalled();
    await player.destroy();
    await expect(player.restart()).rejects.toMatchObject({
      code: 'PCM_PLAYER_DESTROYED',
    });
  });

  test('seekTo passes the position in microseconds', async () => {
    const player = await createPcmPlayer(BUFFER_ID);
    await player.seekTo(2_500_000);
    expect(mockNative.seekPcmPlayer).toHaveBeenCalledWith(
      player.playerId,
      2_500_000
    );
    await expect(player.seekTo(Number.NaN)).rejects.toMatchObject({
      code: 'PCM_PLAYER_INVALID_CONFIG',
    });
  });

  test('getStatus reads the state and the position in microseconds', async () => {
    const player = await createPcmPlayer(BUFFER_ID);
    mockNative.getPcmPlayerStatus.mockResolvedValue({
      playerId: player.playerId,
      bufferId: BUFFER_ID,
      state: 'paused',
      positionUs: 1_500_000,
    });
    await expect(player.getStatus()).resolves.toEqual({
      playerId: player.playerId,
      bufferId: BUFFER_ID,
      state: 'paused',
      positionUs: 1_500_000,
    });
  });

  test('a destroyed player rejects with PCM_PLAYER_DESTROYED', async () => {
    const player = await createPcmPlayer(BUFFER_ID);
    await player.destroy();
    await expect(player.seekTo(0)).rejects.toMatchObject({
      code: 'PCM_PLAYER_DESTROYED',
    });
    await expect(player.getStatus()).rejects.toMatchObject({
      code: 'PCM_PLAYER_DESTROYED',
    });
  });
});
