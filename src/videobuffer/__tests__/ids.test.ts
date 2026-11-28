jest.mock('../../imagebuffer', () => ({
  exportOfflineImageBufferFrame: jest.fn(),
  releasePipelineImageBuffer: jest.fn(),
  getOfflineImageBufferInfo: jest.fn(async (id: string) => ({
    bufferId: id,
    kind: 'offlineImageBuffer',
    state: 'immutable',
    frameCount: 2,
    totalBytes: 4096,
    storageKind: 'ram',
  })),
}));

jest.mock('react-native', () => {
  const listeners: Array<(event: unknown) => void> = [];
  const mockNative = {
    createOfflineVideoBufferFromFile: jest.fn(),
    createEmptyLiveVideoBuffer: jest.fn(),
    ingestFileToLiveVideoBuffer: jest.fn(),
    finalizeLiveVideoBuffer: jest.fn(),
    getVideoBufferInfo: jest.fn(),
    getVideoKeyframeTimes: jest.fn(),
    releasePipelineVideoBuffer: jest.fn(),
    createOfflineImageBufferFromVideo: jest.fn(),
    createOfflineAudioBufferFromVideo: jest.fn(),
    configureCodecs: jest.fn(),
    cancelDecode: jest.fn(),
    exportVideo: jest.fn(),
    probeVideoFileDuration: jest.fn(),
    probeVideoFileContainer: jest.fn(),
  };
  return {
    Platform: { OS: 'ios' },
    NativeModules: { SherpaOnnx: {} },
    NativeEventEmitter: class {
      addListener(
        event: string,
        cb: (event: unknown) => void
      ): { remove: () => void } {
        if (event === 'SherpaOnnxVideoEvent' || event === 'decodeProgress')
          listeners.push(cb);
        return {
          remove: () => {
            const i = listeners.indexOf(cb);
            if (i >= 0) listeners.splice(i, 1);
          },
        };
      }
    },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    __mockNative: mockNative,
    __emitVideo: (event: unknown) => {
      for (const cb of listeners) cb(event);
    },
    __listenerCount: () => listeners.length,
  };
});

import {
  createEmptyLiveVideoBuffer,
  createLiveAudioBufferFromLiveVideo,
  createOfflineAudioBufferFromVideo,
  createOfflineImageBufferFromVideo,
  createOfflineVideoBufferFromFile,
  exportVideo,
  finalizeLiveVideoBuffer,
  probeVideoFileContainer,
  probeVideoFileDuration,
  ingestFileToLiveVideoBuffer,
  subscribeLiveVideoBufferEvents,
} from '../index';
import {
  resolveLiveVideoBufferId,
  resolveOfflineVideoBufferId,
  resolvePipelineVideoBufferId,
} from '../ids';

const OFF = 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';
const LIVE = 'vid_live_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';

describe('videobuffer id resolvers', () => {
  it('accepts branded offline ids and refs', () => {
    expect(resolveOfflineVideoBufferId(OFF)).toBe(OFF);
    expect(
      resolveOfflineVideoBufferId({
        bufferId: OFF as never,
        info: {
          bufferId: OFF,
          kind: 'offlineVideoBuffer',
          state: 'immutable',
          frameCount: 1,
          audio: null,
        },
      })
    ).toBe(OFF);
  });

  it('accepts finished live ids as offline sources', () => {
    expect(resolveOfflineVideoBufferId(LIVE)).toBe(LIVE);
    expect(
      resolveOfflineVideoBufferId({
        bufferId: LIVE as never,
        info: {
          bufferId: LIVE,
          kind: 'liveVideoBuffer',
          state: 'finished',
          frameCount: 2,
          totalFramesWritten: 2,
          ringEvictedFrames: 0,
          hasActiveSpool: false,
          audio: null,
        },
      })
    ).toBe(LIVE);
  });

  it('rejects malformed ids', () => {
    expect(() => resolveOfflineVideoBufferId('img_off_x')).toThrow(
      /VIDEO_INVALID_ARGUMENT/
    );
    expect(() => resolveLiveVideoBufferId(OFF)).toThrow(
      /VIDEO_INVALID_ARGUMENT/
    );
    expect(() => resolvePipelineVideoBufferId('nope')).toThrow(
      /VIDEO_INVALID_ARGUMENT/
    );
  });

  it('resolvePipelineVideoBufferId accepts both kinds', () => {
    expect(resolvePipelineVideoBufferId(OFF)).toBe(OFF);
    expect(resolvePipelineVideoBufferId(LIVE)).toBe(LIVE);
  });
});

describe('videobuffer public API mapping', () => {
  const rn = jest.requireMock('react-native') as {
    __mockNative: {
      createOfflineVideoBufferFromFile: jest.Mock;
      createEmptyLiveVideoBuffer: jest.Mock;
      ingestFileToLiveVideoBuffer: jest.Mock;
      finalizeLiveVideoBuffer: jest.Mock;
      createOfflineAudioBufferFromVideo: jest.Mock;
      createOfflineImageBufferFromVideo: jest.Mock;
      cancelDecode: jest.Mock;
      configureCodecs: jest.Mock;
      exportVideo: jest.Mock;
      probeVideoFileDuration: jest.Mock;
      probeVideoFileContainer: jest.Mock;
    };
    __emitVideo: (event: unknown) => void;
    __listenerCount: () => number;
  };

  beforeEach(() => {
    jest.clearAllMocks();
  });

  it('maps offline create and brands the handle', async () => {
    rn.__mockNative.createOfflineVideoBufferFromFile.mockResolvedValue({
      bufferId: OFF,
      kind: 'offlineVideoBuffer',
      state: 'immutable',
      frameCount: 12,
    });
    const source = { kind: 'fs' as const, path: '/tmp/a.mp4' };
    const ref = await createOfflineVideoBufferFromFile(source);
    expect(
      rn.__mockNative.createOfflineVideoBufferFromFile
    ).toHaveBeenCalledWith(source, {});
    expect(ref.bufferId).toBe(OFF);
    expect(ref.info.kind).toBe('offlineVideoBuffer');
    expect(ref.info.frameCount).toBe(12);
  });

  it('rejects a string path instead of FileSource', async () => {
    await expect(
      createOfflineVideoBufferFromFile('/tmp/a.mp4' as never)
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: source must be a FileSource/);
    expect(
      rn.__mockNative.createOfflineVideoBufferFromFile
    ).not.toHaveBeenCalled();
  });

  it('maps live create and finalize', async () => {
    rn.__mockNative.createEmptyLiveVideoBuffer.mockResolvedValue({
      bufferId: LIVE,
      kind: 'liveVideoBuffer',
      state: 'recording',
      frameCount: 0,
      totalFramesWritten: 0,
      ringEvictedFrames: 0,
      hasActiveSpool: 'true',
    });
    const live = await createEmptyLiveVideoBuffer({ retention: 'session' });
    expect(live.info.state).toBe('recording');
    expect(live.info.hasActiveSpool).toBe(true);

    rn.__mockNative.finalizeLiveVideoBuffer.mockResolvedValue({
      bufferId: LIVE,
      kind: 'liveVideoBuffer',
      state: 'finished',
      frameCount: 8,
      totalFramesWritten: 8,
      hasActiveSpool: 'true',
    });
    const done = await finalizeLiveVideoBuffer(live);
    expect(done.info.state).toBe('finished');
    expect(resolveOfflineVideoBufferId(done)).toBe(LIVE);
  });

  it('sends the maxDuration retention cap to native', async () => {
    rn.__mockNative.createEmptyLiveVideoBuffer.mockResolvedValue({
      bufferId: LIVE,
      kind: 'liveVideoBuffer',
      state: 'recording',
      frameCount: 0,
      hasActiveSpool: 'true',
    });
    await createEmptyLiveVideoBuffer({
      ringMs: 4000,
      retention: { mode: 'maxDuration', maxMs: 2500 },
    });
    expect(rn.__mockNative.createEmptyLiveVideoBuffer).toHaveBeenCalledWith(
      expect.objectContaining({
        ringMs: 4000,
        retentionMode: 2,
        retentionMs: 2500,
      })
    );
  });

  it('rejects startAt on the live video audio tap', async () => {
    await expect(
      createLiveAudioBufferFromLiveVideo(LIVE, {
        startAt: 'liveEdge',
      } as never)
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: startAt/);
  });

  it('maps ingest FileSource onto the native live id', async () => {
    const source = { kind: 'fs' as const, path: '/tmp/a.mp4' };
    rn.__mockNative.ingestFileToLiveVideoBuffer.mockResolvedValue({
      bufferId: LIVE,
      kind: 'liveVideoBuffer',
      state: 'recording',
      frameCount: 12,
    });
    const info = await ingestFileToLiveVideoBuffer(source, LIVE, {
      pacing: 'asFast',
    });
    expect(rn.__mockNative.ingestFileToLiveVideoBuffer).toHaveBeenCalledWith(
      LIVE,
      source,
      { pacing: 'asFast', includeAudio: true }
    );
    expect(info.frameCount).toBe(12);
  });

  it('rejects a string path for ingest instead of FileSource', async () => {
    await expect(
      ingestFileToLiveVideoBuffer('/tmp/a.mp4' as never, LIVE)
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: source must be a FileSource/);
    expect(rn.__mockNative.ingestFileToLiveVideoBuffer).not.toHaveBeenCalled();
  });

  it('parses live events for the subscribed buffer only', () => {
    const seen: string[] = [];
    const unsub = subscribeLiveVideoBufferEvents(LIVE, (e) => {
      seen.push(e.type);
    });
    expect(rn.__listenerCount()).toBe(1);
    rn.__emitVideo({
      type: 'packetsAppended',
      liveBufferId: LIVE,
      frameCount: 3,
    });
    rn.__emitVideo({ type: 'finished', liveBufferId: 'vid_live_other' });
    expect(seen).toEqual(['packetsAppended']);
    unsub();
    expect(rn.__listenerCount()).toBe(0);
  });

  it('reads the fields native sends in the event payload', () => {
    const seen: Array<{ type: string; totalFramesWritten?: number }> = [];
    const unsub = subscribeLiveVideoBufferEvents(LIVE, (e) => {
      seen.push({ type: e.type, totalFramesWritten: e.totalFramesWritten });
    });
    // Both platforms wrap the native JSON as a string under `payload`.
    rn.__emitVideo(
      JSON.stringify({
        type: 'spoolOverflow',
        liveBufferId: LIVE,
        payload: '{"totalFramesWritten":240}',
      })
    );
    rn.__emitVideo({
      type: 'packetsAppended',
      liveBufferId: LIVE,
      payload: '{}',
    });
    unsub();
    expect(seen).toEqual([
      { type: 'spoolOverflow', totalFramesWritten: 240 },
      { type: 'packetsAppended', totalFramesWritten: undefined },
    ]);
  });

  it('maps createOfflineAudioBufferFromVideo and defaults 16 kHz', async () => {
    rn.__mockNative.createOfflineAudioBufferFromVideo.mockResolvedValue({
      bufferId: 'off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee',
      kind: 'offlinePcmBuffer',
      state: 'immutable',
      sampleRate: 16000,
      channelCount: 1,
      numSamples: 16000,
      durationUs: 1_000_000,
      mediaStartUs: 12500,
      sourceCodec: 'aac',
      sourceSampleRate: 48000,
      sourceChannels: 2,
    });
    const result = await createOfflineAudioBufferFromVideo(OFF, {
      fromUs: 0,
      toUs: 1000000,
    });
    expect(result.audio.info.kind).toBe('offlinePcmBuffer');
    expect(result.mediaStartUs).toBe(12500);
    expect(result.sourceCodec).toBe('aac');
    expect(
      rn.__mockNative.createOfflineAudioBufferFromVideo
    ).toHaveBeenCalledWith(
      OFF,
      expect.objectContaining({
        targetSampleRateHz: 16000,
        startUs: 0,
        endUs: 1000000,
      })
    );
  });

  it('extracts from fromUs to the end when toUs is omitted', async () => {
    rn.__mockNative.createOfflineAudioBufferFromVideo.mockResolvedValue({
      bufferId: 'off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee',
      sampleRate: 16000,
      numSamples: 16000,
    });
    await createOfflineAudioBufferFromVideo(OFF, { fromUs: 250000 });
    expect(
      rn.__mockNative.createOfflineAudioBufferFromVideo
    ).toHaveBeenLastCalledWith(
      OFF,
      expect.objectContaining({ startUs: 250000, endUs: -1 })
    );
  });

  it('reports extraction progress in microseconds', async () => {
    rn.__mockNative.createOfflineAudioBufferFromVideo.mockImplementation(
      async (_id: string, opts: { operationId: string }) => {
        rn.__emitVideo({
          operationId: opts.operationId,
          percent: 40,
          decodedUs: 2000000,
        });
        return {
          bufferId: 'off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee',
          sampleRate: 16000,
          numSamples: 16000,
        };
      }
    );
    const events: Array<{ percent: number; decodedUs: number }> = [];
    await createOfflineAudioBufferFromVideo(OFF, {
      onProgress: (e) => events.push(e),
    });
    expect(events).toEqual([{ percent: 40, decodedUs: 2000000 }]);
  });

  it('rejects an inverted or negative extract range', async () => {
    await expect(
      createOfflineAudioBufferFromVideo(OFF, { fromUs: 5000, toUs: 1000 })
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: toUs must be > fromUs/);
    await expect(
      createOfflineAudioBufferFromVideo(OFF, { fromUs: -1 })
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: fromUs/);
    await expect(
      createOfflineAudioBufferFromVideo(OFF, { toUs: Number.NaN })
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: toUs/);
  });

  it('rejects unsupported export format and codec', async () => {
    await expect(
      exportVideo(OFF, { kind: 'fs', path: '/tmp/out.mp4' }, 'avi' as never)
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: format/);
    await expect(
      exportVideo(OFF, { kind: 'fs', path: '/tmp/out.mp4' }, 'mp4', {
        codec: 'av1' as never,
      })
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: codec/);
    await expect(
      exportVideo(OFF, { kind: 'fs', path: '/tmp/out.mp4' }, 'mp4', {
        codec: 'vp9',
      })
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: codec vp9 requires format/);
    expect(rn.__mockNative.exportVideo).not.toHaveBeenCalled();
  });

  it('allows exportVideo webm + vp9', async () => {
    rn.__mockNative.exportVideo.mockResolvedValue({
      outputKind: 'fs',
      outputPath: '/tmp/out.webm',
    });
    const dest = { kind: 'fs' as const, path: '/tmp/out.webm' };
    await exportVideo(OFF, dest, 'webm', { codec: 'vp9' });
    expect(rn.__mockNative.exportVideo).toHaveBeenCalledWith(
      OFF,
      dest,
      'webm',
      expect.objectContaining({ codec: 'vp9' })
    );
  });

  it('rejects inverted export range', async () => {
    await expect(
      exportVideo(OFF, { kind: 'fs', path: '/tmp/out.mp4' }, 'mp4', {
        fromUs: 1000,
        toUs: 500,
      })
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: toUs/);
    expect(rn.__mockNative.exportVideo).not.toHaveBeenCalled();
  });

  it('rejects a string path for video probe', async () => {
    await expect(probeVideoFileDuration('/tmp/a.mp4' as never)).rejects.toThrow(
      /VIDEO_INVALID_ARGUMENT: source must be a FileSource/
    );
    await expect(
      probeVideoFileContainer('/tmp/a.mp4' as never)
    ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: source must be a FileSource/);
    expect(rn.__mockNative.probeVideoFileDuration).not.toHaveBeenCalled();
    expect(rn.__mockNative.probeVideoFileContainer).not.toHaveBeenCalled();
  });

  it('maps probeVideoFileDuration and returns null on native reject', async () => {
    const source = { kind: 'fs' as const, path: '/tmp/a.mp4' };
    rn.__mockNative.probeVideoFileDuration.mockResolvedValue({
      durationUs: 1_000_000,
      isExact: true,
    });
    await expect(probeVideoFileDuration(source)).resolves.toEqual({
      durationUs: 1_000_000,
      isExact: true,
    });
    expect(rn.__mockNative.probeVideoFileDuration).toHaveBeenCalledWith(source);
    rn.__mockNative.probeVideoFileDuration.mockRejectedValue(
      new Error('VIDEO_NO_VIDEO_TRACK: no video stream')
    );
    await expect(probeVideoFileDuration(source)).resolves.toBeNull();
  });

  it('maps probeVideoFileContainer including optional audio codec', async () => {
    const source = { kind: 'fs' as const, path: '/tmp/a.webm' };
    rn.__mockNative.probeVideoFileContainer.mockResolvedValue({
      inputFormatName: 'matroska,webm',
      codecName: 'vp9',
      codedWidth: 16,
      codedHeight: 16,
      audioCodecName: 'opus',
    });
    await expect(probeVideoFileContainer(source)).resolves.toEqual({
      inputFormatName: 'matroska,webm',
      codecName: 'vp9',
      codedWidth: 16,
      codedHeight: 16,
      audioCodecName: 'opus',
    });
  });

  it('maps exportVideo FileDestination and defaults codec/bitrate', async () => {
    rn.__mockNative.exportVideo.mockResolvedValue({
      outputKind: 'fs',
      outputPath: '/tmp/out.mp4',
    });
    const dest = { kind: 'fs' as const, path: '/tmp/out.mp4' };
    const ref = await exportVideo(OFF, dest, 'webm');
    expect(ref).toEqual({ kind: 'fs', path: '/tmp/out.mp4' });
    expect(rn.__mockNative.exportVideo).toHaveBeenCalledWith(
      OFF,
      dest,
      'webm',
      expect.objectContaining({
        codec: 'h264',
        bitrate: 2_000_000,
        maxSide: 0,
      })
    );
  });

  it('wires operationId and maps image-from-video progress', async () => {
    rn.__mockNative.createOfflineImageBufferFromVideo.mockImplementation(
      async (_id: string, opts: { operationId?: string }) => {
        rn.__emitVideo({
          operationId: opts.operationId,
          percent: 50,
          completed: 1,
          total: 2,
          ptsUs: 33333,
        });
        return { imageBufferId: 'img_off_1', frameCount: 2 };
      }
    );
    const events: Array<{
      percent: number;
      completed: number;
      total: number;
      ptsUs: number;
    }> = [];
    const result = await createOfflineImageBufferFromVideo(OFF, {
      onProgress: (e) => events.push(e),
    });
    expect(result.bufferId).toBe('img_off_1');
    expect(result.info).toEqual({
      bufferId: 'img_off_1',
      kind: 'offlineImageBuffer',
      state: 'immutable',
      frameCount: 2,
      totalBytes: 4096,
      storageKind: 'ram',
    });
    expect(events).toEqual([
      { percent: 50, completed: 1, total: 2, ptsUs: 33333 },
    ]);
    expect(
      rn.__mockNative.createOfflineImageBufferFromVideo
    ).toHaveBeenCalledWith(
      OFF,
      expect.objectContaining({
        operationId: expect.stringMatching(/^vid_img_/),
      })
    );
    expect(rn.__listenerCount()).toBe(0);
  });

  it('rejects an already-aborted image-from-video signal without a native call', async () => {
    const controller = new AbortController();
    controller.abort();
    await expect(
      createOfflineImageBufferFromVideo(OFF, { signal: controller.signal })
    ).rejects.toThrow(/VIDEO_CANCELLED/);
    expect(
      rn.__mockNative.createOfflineImageBufferFromVideo
    ).not.toHaveBeenCalled();
    expect(rn.__mockNative.cancelDecode).not.toHaveBeenCalled();
  });

  it('forwards decodePolicy on createOfflineVideoBufferFromFile', async () => {
    rn.__mockNative.createOfflineVideoBufferFromFile.mockResolvedValue({
      bufferId: 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee',
      kind: 'offlineVideoBuffer',
      state: 'immutable',
      frameCount: 1,
    });
    await createOfflineVideoBufferFromFile(
      { kind: 'fs', path: '/tmp/a.mp4' },
      { decodePolicy: 'software' }
    );
    expect(
      rn.__mockNative.createOfflineVideoBufferFromFile
    ).toHaveBeenCalledWith(
      { kind: 'fs', path: '/tmp/a.mp4' },
      { decodePolicy: 'software' }
    );
  });
});
