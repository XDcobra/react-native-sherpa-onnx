import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

/** A live pipeline start whose input id was moved into an offline buffer says so. */
describe('live pipeline starts report a moved live buffer as AUDIO_BUFFER_INVALIDATED', () => {
  const androidHelpers = [
    'stt/facade/SherpaOnnxOnlineSttHelper.kt',
    'stt/facade/SherpaOnnxOfflineSttLivePipelineHelper.kt',
    'kws/facade/SherpaOnnxKwsHelper.kt',
    'slid/facade/SherpaOnnxLanguageIdLivePipelineHelper.kt',
    'audiotagging/facade/SherpaOnnxAudioTaggingLivePipelineHelper.kt',
    'speakeridentification/facade/SherpaOnnxSpeakerIdentificationLivePipelineHelper.kt',
    'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
    'separation/facade/SherpaOnnxSeparationHelper.kt',
    'vad/facade/SherpaOnnxVadHelper.kt',
    'diarization/facade/SherpaOnnxDiarizationHelper.kt',
    'tts/core/SherpaOnnxTtsCoordinator.kt',
  ];
  it.each(androidHelpers)('Android %s', (file) => {
    expect(read(`android/src/main/java/com/sherpaonnx/${file}`)).toContain(
      'rejectMissingLive('
    );
  });

  const iosBridges = [
    'stt/bridge/SherpaOnnx+OnlineSTT.mm',
    'stt/bridge/SherpaOnnx+STT.mm',
    'kws/bridge/SherpaOnnx+KeywordSpotting.mm',
    'slid/bridge/SherpaOnnx+LanguageIdLive.mm',
    'audio-tagging/bridge/SherpaOnnx+AudioTaggingLive.mm',
    'speaker-identification/bridge/SherpaOnnx+SpeakerIdentificationLive.mm',
    'enhancement/bridge/SherpaOnnx+EnhancementOnline.mm',
    'enhancement/bridge/SherpaOnnx+EnhancementOffline.mm',
    'separation/bridge/SherpaOnnx+SeparationOffline.mm',
    'vad/bridge/SherpaOnnx+VAD.mm',
    'diarization/bridge/SherpaOnnx+DiarizationStreaming.mm',
    'tts/bridge/SherpaOnnx+TTSOnline.mm',
  ];
  it.each(iosBridges)('iOS %s', (file) => {
    const src = read(`ios/${file}`);
    expect(src).toContain('AUDIO_BUFFER_INVALIDATED');
    expect(src).toContain(
      'was moved into an offline buffer and is no longer valid'
    );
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
  ];
  it.each(typeFiles)('documents the code in %s', (file) => {
    expect(read(`src/${file}`)).toContain('`AUDIO_BUFFER_INVALIDATED`');
  });
});
