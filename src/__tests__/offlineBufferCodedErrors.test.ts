import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');

const C = 'android/src/main/cpp/jni/';
const J = 'android/src/main/java/com/sherpaonnx/';

/**
 * An offline feature run whose input buffer fails (missing, a mapped file changed in place, a bad
 * range) rejects with one coded error on both platforms (`so_offline_audio_view_error`: the
 * module's not-found code, else the audio code). Android crosses JNI with
 * `NativeCodedException`, which the helper rejects with as it is; nothing parses error text.
 */
describe('coded failures of offline feature buffers', () => {
  const jniThrowing = [
    'stt/sherpa-onnx-stt-jni.cpp',
    'audio_tagging/sherpa-onnx-audio-tagging-jni.cpp',
    'slid/sherpa-onnx-slid-jni.cpp',
    'enhancement/sherpa-onnx-enhancement-jni.cpp',
    'diarization/sherpa-onnx-diarization-jni.cpp',
    'vad/sherpa-onnx-vad-jni.cpp',
    'separation/sherpa-onnx-separation-jni.cpp',
    'speaker-embedding/sherpa-onnx-speaker-embedding-jni.cpp',
  ];
  it.each(jniThrowing)('%s throws the coded view failure', (file) => {
    const src = read(C + file);
    expect(src).toContain('JniAcquireOfflinePcmOrThrow(');
    expect(src).not.toMatch(/JniAcquireOfflinePcm\(env/);
  });

  it.each([
    'tts/sherpa-onnx-tts-jni.cpp',
    'alignment/sherpa-onnx-alignment-jni.cpp',
  ])('%s maps a failed view to the shared coded error', (file) => {
    expect(read(C + file)).toContain('so_offline_audio_view_error(');
  });

  it('the alignment and punctuation JNI throw coded errors, not "CODE: message" text', () => {
    const alignment = read(C + 'alignment/sherpa-onnx-alignment-jni.cpp');
    expect(alignment).not.toMatch(/runtime_error\("ALIGNMENT_/);
    expect(alignment).not.toMatch(
      /ThrowRuntimeException\(\s*env,\s*"ALIGNMENT_/
    );
    const punctuation = read(C + 'punctuation/sherpa-onnx-punctuation-jni.cpp');
    expect(punctuation).toMatch(/JniThrowCoded\(env, errCode/);
  });

  const kotlin = [
    'stt/facade/SherpaOnnxSttHelper.kt',
    'audiotagging/facade/SherpaOnnxAudioTaggingHelper.kt',
    'slid/facade/SherpaOnnxLanguageIdHelper.kt',
    'enhancement/facade/SherpaOnnxEnhancementHelper.kt',
    'diarization/facade/SherpaOnnxDiarizationHelper.kt',
    'vad/facade/SherpaOnnxVadHelper.kt',
    'separation/facade/SherpaOnnxSeparationHelper.kt',
    'tts/service/TtsBatchGenerationService.kt',
    'punctuation/facade/SherpaOnnxPunctuationHelper.kt',
    'alignment/facade/SherpaOnnxAlignmentHelper.kt',
  ];
  it.each(kotlin)('%s rejects a native coded failure as it is', (file) => {
    const src = read(J + file);
    expect(src).toMatch(/catch \(e: NativeCodedException\)/);
    expect(src).not.toMatch(/contains\("not found"/);
    expect(src).not.toMatch(/contains\("released"\)/);
  });

  it('the speaker embedding helper rejects a coded failure by its code, no "CODE: message" text', () => {
    const src = read(
      J + 'speakerembedding/facade/SherpaOnnxSpeakerEmbeddingHelper.kt'
    );
    expect(src).toContain('(e as? NativeCodedException)?.code');
    expect(src).toContain('throw NativeCodedException(code, error)');
    expect(src).not.toMatch(/startsWith\("SPEAKER_EMBEDDING_/);
    expect(src).not.toMatch(/substring(Before|After)\(':'\)/);
    expect(src).not.toMatch(/Exception\("\$[A-Z_]+: /);
  });

  const ios = [
    'ios/stt/bridge/SherpaOnnx+STT.mm',
    'ios/audio-tagging/bridge/SherpaOnnx+AudioTagging.mm',
    'ios/slid/bridge/SherpaOnnx+LanguageIdOffline.mm',
    'ios/enhancement/bridge/SherpaOnnx+EnhancementOffline.mm',
    'ios/diarization/bridge/SherpaOnnx+DiarizationOffline.mm',
    'ios/diarization/bridge/SherpaOnnx+DiarizationStreaming.mm',
    'ios/vad/bridge/SherpaOnnx+VAD.mm',
    'ios/separation/bridge/SherpaOnnx+SeparationOffline.mm',
    'ios/tts/bridge/SherpaOnnx+TTSBatch.mm',
    'ios/alignment/bridge/SherpaOnnx+Alignment.mm',
    'ios/speaker-embedding/bridge/SherpaOnnx+SpeakerEmbeddingInference.mm',
  ];
  it.each(ios)(
    '%s rejects every failed offline view with the shared coded error',
    (file) => {
      const src = read(file);
      const calls = [...src.matchAll(/pa_acquire_offline_sample_view\(/g)];
      expect(calls.length).toBeGreaterThan(0);
      for (const call of calls) {
        const after = src.slice(call.index!, call.index! + 900);
        expect(after).toContain('so_offline_audio_view_error(');
      }
    }
  );
});
