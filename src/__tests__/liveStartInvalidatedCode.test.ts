import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

/** The tail every platform appends to "<label> <id>" for a moved live audio buffer. */
const MOVED_SUFFIX = ' was moved into an offline buffer and is no longer valid';

const kotlinTemplate = read(
  'android/src/main/java/com/sherpaonnx/audio/pipeline/LiveLookupFailure.kt'
);

/** A live pipeline start whose input id was moved into an offline buffer says so. */
describe('live pipeline starts report a moved live buffer as AUDIO_BUFFER_INVALIDATED', () => {
  it('the Kotlin template carries the shared message tail', () => {
    expect(kotlinTemplate).toContain(`"$label $bufferId${MOVED_SUFFIX}"`);
  });

  const androidStarters = [
    'stt/facade/SherpaOnnxOfflineSttLivePipelineHelper.kt',
    'slid/facade/SherpaOnnxLanguageIdLivePipelineHelper.kt',
    'audiotagging/facade/SherpaOnnxAudioTaggingLivePipelineHelper.kt',
    'speakeridentification/facade/SherpaOnnxSpeakerIdentificationLivePipelineHelper.kt',
    'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
    'separation/facade/SherpaOnnxSeparationHelper.kt',
    'tts/core/SherpaOnnxTtsCoordinator.kt',
    'pcm/PcmPlayerService.kt',
  ];

  // Every starter checks its buffers through the shared LiveStart (liveStartSharedAcquisition
  // .test.ts): none looks a live buffer up or classifies a moved one on its own.
  it.each(androidStarters)('Android %s has no own live lookup', (file) => {
    const src = read(`android/src/main/java/com/sherpaonnx/${file}`);
    expect(src).toContain('withLiveStart(');
    expect(src).not.toContain('PipelineAudioRegistry.getLive(');
    expect(src).not.toContain('rejectMissingBuffer(');
    expect(src).not.toContain('rejectMissingLive(');
  });

  const iosStarters = [
    'stt/bridge/SherpaOnnx+STT.mm',
    'slid/bridge/SherpaOnnx+LanguageIdLive.mm',
    'audio-tagging/bridge/SherpaOnnx+AudioTaggingLive.mm',
    'speaker-identification/bridge/SherpaOnnx+SpeakerIdentificationLive.mm',
    'enhancement/bridge/SherpaOnnx+EnhancementOffline.mm',
    'separation/bridge/SherpaOnnx+SeparationOffline.mm',
    'tts/bridge/SherpaOnnx+TTSOnline.mm',
    'pcm/SherpaOnnx+PcmPlayer.mm',
  ];

  // A live registry lookup that decides a start.
  const IOS_LOOKUP =
    /pa_get_live_entry\(|g_pa_live\.find\(|pa_is_live_invalidated\(/;

  it.each(iosStarters)(
    'iOS %s checks its buffers with the shared buf_acquire_start',
    (file) => {
      const src = read(`ios/${file}`);
      expect(src).toContain('buf_acquire_start(');
      const lines = src.split('\n');
      lines.forEach((line, i) => {
        if (!IOS_LOOKUP.test(line)) return;
        const window = lines.slice(i, i + 12).join('\n');
        // The offline-buffer probe of the STT bridge and the PCM drain's liveness check are not
        // start lookups.
        const allowed =
          window.includes('Offline audio buffer not found') ||
          line.includes('session_->bufferId');
        expect({ file, line: i + 1, text: line.trim(), allowed }).toEqual({
          file,
          line: i + 1,
          text: line.trim(),
          allowed: true,
        });
      });
    }
  );

  it('the shared segmentation engine checks its buffer through the shared start check', () => {
    const seg = read('android/src/main/cpp/segmentbuffer/SegEngine.cpp');
    expect(seg).toContain('buf_acquire_start(');
    expect(seg).toContain('StartCodesId::Segmentation');
    expect(seg).not.toContain('pa_is_live_invalidated(');
  });

  it('the PCM player classifies live or offline audio in the shared start check', () => {
    const pcmIos = read('ios/pcm/SherpaOnnx+PcmPlayer.mm');
    expect(pcmIos).toContain('spec.acceptOffline = true;');
    const pcmAndroid = read(
      'android/src/main/java/com/sherpaonnx/pcm/PcmPlayerService.kt'
    );
    expect(pcmAndroid).toContain('acceptOffline = true');
  });

  it('older Android messages use the same tail', () => {
    for (const file of [
      'android/src/main/java/com/sherpaonnx/SherpaOnnxModule.kt',
      'android/src/main/java/com/sherpaonnx/audio/pipeline/PipelineAudioRegistry.kt',
    ]) {
      const src = read(file);
      expect(src).not.toContain('was transferred and is invalidated');
      expect(src).toContain(MOVED_SUFFIX);
    }
  });

  const typeFiles = [
    'stt/streamingTypes.ts',
    'stt/types.ts',
    'kws/types.ts',
    'language-identification/types.ts',
    'audio-tagging/types.ts',
    'speaker-identification/types.ts',
    'enhancement/types.ts',
    'enhancement/streamingTypes.ts',
    'separation/types.ts',
    'vad/types.ts',
    'diarization/streamingTypes.ts',
    'tts/types.ts',
    'pcm/pcmPlayer.ts',
    'segment/index.ts',
  ];
  it.each(typeFiles)('documents the code in %s', (file) => {
    expect(read(`src/${file}`)).toContain('`AUDIO_BUFFER_INVALIDATED`');
  });
});
