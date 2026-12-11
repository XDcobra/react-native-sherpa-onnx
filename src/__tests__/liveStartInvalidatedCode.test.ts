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
    'pcm/PcmPlayerService.kt',
  ];

  // Every `val x = PipelineAudioRegistry.getLive(...)` of a starter whose null branch rejects.
  const GET_LIVE = /val (\w+) = PipelineAudioRegistry\.getLive\(/g;

  it.each(androidStarters)(
    'Android %s rejects every missing live lookup through rejectMissingBuffer',
    (file) => {
      const src = read(`android/src/main/java/com/sherpaonnx/${file}`);
      let sites = 0;
      for (const m of src.matchAll(GET_LIVE)) {
        const rest = src.slice(m.index! + m[0].length);
        const branch = new RegExp(`if \\(${m[1]} == null[^{]*\\{`).exec(rest);
        // A lookup without a null branch must fail here, not be skipped silently.
        expect({ file, lookup: m[0] + m[1], branch: !!branch }).toEqual({
          file,
          lookup: m[0] + m[1],
          branch: true,
        });
        if (!branch) continue;
        sites += 1;
        const body = rest.slice(
          branch.index,
          branch.index + branch[0].length + 220
        );
        expect(body).toContain('rejectMissingBuffer(');
      }
      expect(sites).toBeGreaterThan(0);
      expect(src).not.toContain('rejectMissingLive(');
    }
  );

  it('Android reports the number of live lookups it checks', () => {
    let total = 0;
    for (const file of androidStarters) {
      const src = read(`android/src/main/java/com/sherpaonnx/${file}`);
      total += (src.match(/rejectMissingBuffer\(/g) ?? []).length;
    }
    // stt 2, kws 1, slid 1, tagging 1, speaker 1, enhancement 4, separation 2, vad 1,
    // diarization 1, tts 1, pcm 1.
    expect(total).toBe(16);
  });

  const iosStarters = [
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
    'pcm/SherpaOnnx+PcmPlayer.mm',
  ];

  // A live registry lookup that decides a start; the invalidated check must follow closely.
  const IOS_LOOKUP = /pa_get_live_entry\(|g_pa_live\.find\(|getLiveEntry\w*\(/g;

  it.each(iosStarters)(
    'iOS %s checks the invalidated ids near every live lookup and shares the message tail',
    (file) => {
      const src = read(`ios/${file}`);
      const lines = src.split('\n');
      let sites = 0;
      lines.forEach((line, i) => {
        if (!new RegExp(IOS_LOOKUP.source).test(line)) return;
        if (!/^\s*(auto|std::shared_ptr)[^=]*=|find\(/.test(line)) return;
        const window = lines.slice(i, i + 12).join('\n');
        // The offline-buffer probe of the STT bridge is not a live start lookup.
        if (window.includes('Offline audio buffer not found')) return;
        sites += 1;
        // A lookup with no invalidated check in reach fails, whatever else it does.
        expect({ file, line: i + 1, text: line.trim(), window }).toEqual({
          file,
          line: i + 1,
          text: line.trim(),
          window: expect.stringMatching(
            /pa_is_live_invalidated\(|g_pa_invalidated_live_ids/
          ),
        });
      });
      expect(sites).toBeGreaterThan(0);
      expect(src).toContain('AUDIO_BUFFER_INVALIDATED');
      expect(src).toContain(MOVED_SUFFIX);
      // The text is "<label> %@ was moved ..." exactly like the Kotlin template.
      for (const m of src.matchAll(/@"([^"]*)%@ was moved[^"]*"/g)) {
        expect(m[0].endsWith(`${MOVED_SUFFIX}"`)).toBe(true);
      }
    }
  );

  it('iOS reports the number of live lookups it checks', () => {
    let total = 0;
    for (const file of iosStarters) {
      const lines = read(`ios/${file}`).split('\n');
      lines.forEach((line, i) => {
        if (!new RegExp(IOS_LOOKUP.source).test(line)) return;
        if (!/^\s*(auto|std::shared_ptr)[^=]*=|find\(/.test(line)) return;
        if (
          lines
            .slice(i, i + 12)
            .join('\n')
            .includes('Offline audio buffer not found')
        )
          return;
        total += 1;
      });
    }
    expect(total).toBe(16);
  });

  it('the shared segmentation engine and the PCM player use the same tail', () => {
    const seg = read('android/src/main/cpp/segmentbuffer/SegEngine.cpp');
    expect(seg).toContain('"AUDIO_BUFFER_INVALIDATED"');
    expect(seg).toContain(`"${MOVED_SUFFIX}"`);
    const pcmIos = read('ios/pcm/SherpaOnnx+PcmPlayer.mm');
    expect(pcmIos).toContain(`@"Audio buffer %@${MOVED_SUFFIX}"`);
    const pcmAndroid = read(
      'android/src/main/java/com/sherpaonnx/pcm/PcmPlayerService.kt'
    );
    expect(pcmAndroid).toContain('"Audio buffer"');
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
