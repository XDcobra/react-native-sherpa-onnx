import { expectNativeShape } from '../../../test/jest/nativeResultShape';

it('keeps live retention, audio metadata and microsecond positions', () => {
  expectNativeShape('video_info', {
    audioChannels: 2,
    audioCodec: 'aac',
    audioDecodable: 'true',
    audioDurationUs: 1000000,
    audioSampleRate: 48000,
    audioStartUs: 250000,
    bufferId: 'vid',
    frameCount: 32,
    hasActiveSpool: 'true',
    kind: 'liveVideoBuffer',
    liveEdgeUs: 4294967296,
    ringEvictedFrames: 8,
    seekableEndUs: 4294967296,
    seekableStartUs: 100000,
    state: 'finished',
    totalFramesWritten: 40,
  });
  expectNativeShape('video_duration', {
    durationUs: 4294967296,
    isExact: true,
  });
  expectNativeShape('video_audio_tap', { mediaStartUs: 4294967296 });
});

it('keeps thumbnail timestamps and the shared render time precision', () => {
  expectNativeShape('video_thumbnails', {
    decodePath: 'hardware',
    frames: [
      { outPtsUs: 4294967296, sourceFrameIndex: 12, sourcePtsUs: 400000 },
    ],
    height: 90,
    imageBufferId: 'img',
    renderMs: 1.5,
    renderer: 'gpu',
    width: 160,
  });
});
