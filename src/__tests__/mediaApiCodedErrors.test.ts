import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

const kotlinAndIos = [
  'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt',
  'android/src/main/java/com/sherpaonnx/audiopeaks/AudioPeaksService.kt',
  'android/src/main/java/com/sherpaonnx/audiomix/AudioMixService.kt',
  'android/src/main/java/com/sherpaonnx/image/ImageBufferService.kt',
  'android/src/main/java/com/sherpaonnx/segment/core/SegmentLinkMapRegistry.kt',
  'android/src/main/java/com/sherpaonnx/reader/facade/SherpaOnnxReaderHelper.kt',
  'android/src/main/java/com/sherpaonnx/audio/AudioSaveRanges.kt',
  'ios/audio/bridge/SherpaOnnx+PipelineAudio.mm',
  'ios/segment/bridge/SherpaOnnx+SegmentLinkMap.mm',
];

const forbidden = [
  'substringBefore(":")',
  "substringBefore(':')",
  'Regex("^[A-Z_]+:',
  'startsWith("AUDIO_',
  'startsWith("DECODE_',
  'startsWith("PROBE_',
  'startsWith("IMAGE_',
  'startsWith("VIDEO_',
  'startsWith("FILEIO_',
  'find("DECODE_")',
  'find("PROBE_")',
  'rfind("AUDIO_',
  'hasPrefix:@"AUDIO_',
  'find("SEGMENT_LINK',
  "find(':')",
  'contains("CANCELLED")',
  'containsString:@"CANCELLED"',
  'find("CANCELLED")',
  'contains("mapped by an audio buffer")',
  'contains("AUDIO_SAVE_',
];

const producers = [
  'android/src/main/cpp/jni/audio/AudioDecodeSession.cpp',
  'android/src/main/cpp/jni/audio/AudioVisualization.cpp',
  'android/src/main/cpp/jni/audio/AudioVisualizationSidecar.cpp',
  'android/src/main/cpp/jni/audio/AudioEncodeSession.cpp',
  'android/src/main/cpp/jni/audio/audio_decode_jni.cpp',
  'android/src/main/cpp/jni/audio/audio_visualization_jni.cpp',
  'android/src/main/cpp/jni/audio/audio_encode_jni.cpp',
  'android/src/main/cpp/jni/audio/FfmpegFormatGuard.cpp',
  'android/src/main/cpp/segmentbuffer/SegmentLinkMapRegistry.cpp',
];

describe('media API coded errors', () => {
  it.each(kotlinAndIos)(
    '%s does not read an error code out of message text',
    (file) => {
      const src = read(file);
      for (const needle of forbidden) {
        expect(src).not.toContain(needle);
      }
    }
  );

  it.each(producers)('%s no longer throws coded runtime_error text', (file) => {
    const src = read(file);
    expect(src).not.toMatch(/runtime_error\("DECODE_/);
    expect(src).not.toMatch(/runtime_error\("PROBE_/);
    expect(src).not.toMatch(/runtime_error\("AUDIO_/);
  });
});
