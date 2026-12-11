import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

const J = 'android/src/main/java/com/sherpaonnx/';

/**
 * A refused write into a pipeline's live output has one outcome on every pipeline and both
 * platforms (common/LiveOutputState.h): a released output fails with the module's not-found code
 * and names the buffer, a finalized one ends normally. Every worker decides it through the one
 * shared look (iOS SoLiveOutputs, Android LiveOutputs over the same JNI look), none reads the
 * output state on its own.
 */
describe('a live output that goes away while a pipeline writes it', () => {
  const iosWorkers = [
    'ios/stt/pipeline/SttPipelineWorker.mm',
    'ios/kws/pipeline/KwsStreamingPipelineWorker.mm',
    'ios/vad/pipeline/VadPipelineWorker.mm',
    'ios/diarization/pipeline/DiarizationStreamingPipelineWorker.mm',
    'ios/enhancement/EnhancementPipelineWorker.mm',
    'ios/punctuation/bridge/SherpaOnnx+OnlinePunctuation.mm',
    'ios/stt/pipeline/SttOfflineLivePipelineWorker.mm',
    'ios/slid/pipeline/SlidOfflineLivePipelineWorker.mm',
    'ios/audio-tagging/pipeline/AudioTaggingOfflineLivePipelineWorker.mm',
    'ios/speaker-identification/pipeline/SpeakerIdentificationOfflineLivePipelineWorker.mm',
    'ios/enhancement/EnhancementOfflineLivePipelineWorker.mm',
    'ios/separation/SeparationOfflineLivePipelineWorker.mm',
    'ios/tts/pipeline/TtsOfflineLivePipelineWorker.mm',
    'ios/punctuation/pipeline/PunctuationOfflineLivePipelineWorker.mm',
  ];
  it.each(iosWorkers)('%s looks at its outputs through SoLiveOutputs', (f) => {
    const src = read(f);
    expect(src).toMatch(/SoLiveOutputs\s*\w*\(StartCodesId::/);
    expect(src).not.toContain('so_output_finished');
    expect(src).not.toContain('isOutputFinalized');
  });

  const androidWorkers = [
    'stt/pipeline/SttPipelineWorker.kt',
    'kws/pipeline/KwsStreamingPipelineWorker.kt',
    'vad/pipeline/VadPipelineWorker.kt',
    'diarization/pipeline/DiarizationStreamingPipelineWorker.kt',
    'enhancement/pipeline/EnhancementPipelineWorker.kt',
    'punctuation/pipeline/PunctuationPipelineWorker.kt',
    'stt/pipeline/SttOfflineLivePipelineWorker.kt',
    'slid/pipeline/SlidOfflineLivePipelineWorker.kt',
    'audiotagging/pipeline/AudioTaggingOfflineLivePipelineWorker.kt',
    'speakeridentification/pipeline/SpeakerIdentificationOfflineLivePipelineWorker.kt',
    'enhancement/pipeline/EnhancementOfflineLivePipelineWorker.kt',
    'separation/pipeline/SeparationOfflineLivePipelineWorker.kt',
    'tts/pipeline/TtsOfflineLivePipelineWorker.kt',
    'punctuation/pipeline/PunctuationOfflineLivePipelineWorker.kt',
  ];
  it.each(androidWorkers)(
    '%s looks at its outputs through LiveOutputs',
    (f) => {
      const src = read(J + f);
      expect(src).toContain('LiveOutputs(');
      expect(src).toContain('StartCodesId.');
      expect(src).not.toContain('isOutputFinalized');
      expect(src).not.toMatch(/outputEntry\.state ==/);
    }
  );

  it('text and segment entries carry the unregistered flag set under the registry lock', () => {
    const cpp = 'android/src/main/cpp/';
    expect(read(cpp + 'textbuffer/TxtLiveEntry.h')).toContain(
      'std::atomic<bool> unregistered_{false};'
    );
    expect(read(cpp + 'segmentbuffer/SegLiveEntry.h')).toContain(
      'std::atomic<bool> unregistered_{false};'
    );
    expect(read(cpp + 'textbuffer/TextRegistry.cpp')).toMatch(
      /live->unregistered_ = true;\s*g_txt_live\.erase\(l\);/
    );
    expect(read(cpp + 'segmentbuffer/SegmentRegistry.cpp')).toMatch(
      /live->unregistered_ = true;\s*g_seg_live\.erase\(lit\);/
    );
  });

  it('the completion carries the buffer into the rejection userInfo on both platforms', () => {
    expect(read(J + 'livePipeline/StreamingPipelineEvents.kt')).toContain(
      'putMap("errorBuffer"'
    );
    expect(
      read('ios/pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.mm')
    ).toContain('payload[@"errorBuffer"]');
    expect(read('src/audiobuffer/streamingPipelineControl.ts')).toContain(
      'bufferRole: buffer.bufferRole'
    );
  });
});
