import * as fs from 'fs';
import * as path from 'path';

const root = path.resolve(__dirname, '..', '..');
const read = (p: string) => fs.readFileSync(path.join(root, p), 'utf8');
const J = 'android/src/main/java/com/sherpaonnx';

/** Bridge files whose error codes come from a code row or a constants object, never a literal. */
const FILES = [
  `${J}/tts/service/TtsInitializationService.kt`,
  'ios/tts/pipeline/TtsOfflineLivePipelineWorker.h',
  'ios/tts/pipeline/TtsOfflineLivePipelineWorker.mm',
  `${J}/tts/pipeline/TtsOfflineLivePipelineWorker.kt`,
  `${J}/speakerembedding/facade/SherpaOnnxSpeakerEmbeddingHelper.kt`,
  `${J}/speakeridentification/facade/SherpaOnnxSpeakerIdentificationLivePipelineHelper.kt`,
  `${J}/speakeridentification/pipeline/SpeakerIdentificationOfflineLivePipelineWorker.kt`,
  'ios/speaker-identification/bridge/SherpaOnnx+SpeakerIdentificationLive.mm',
  'ios/speaker-identification/pipeline/SpeakerIdentificationOfflineLivePipelineWorker.h',
];

const CODE_LITERAL =
  /@?"(TTS|SPEAKER_EMBEDDING|SPEAKER_IDENTIFICATION)_[A-Z_]+"/;

const stripComments = (src: string) =>
  src.replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '');

describe('bridge code literals', () => {
  it.each(FILES)('%s has no module code literal', (file) => {
    const lines = stripComments(read(file)).split('\n');
    const hits = lines.filter((l) => CODE_LITERAL.test(l));
    expect(hits).toEqual([]);
  });

  it('SherpaOnnxModule rejects speaker and TTS init codes through constants', () => {
    const src = stripComments(read(`${J}/SherpaOnnxModule.kt`));
    expect(src).not.toMatch(
      /"(SPEAKER_EMBEDDING_(DETECT|INIT|COMPUTE|DESTROY)_FAILED|SPEAKER_IDENTIFICATION_LABEL_FAILED|TTS_INIT_FAILED)"/
    );
  });

  it('the Kotlin and C++ speaker identification codes are the same strings', () => {
    const header = read(
      'android/src/main/cpp/speaker-embedding/speaker-identification-codes.h'
    );
    const kotlin = read(
      `${J}/speakeridentification/core/SpeakerIdentificationErrorCodes.kt`
    );
    const codes = (src: string) =>
      [...src.matchAll(/"(SPEAKER_IDENTIFICATION_[A-Z_]+)"/g)]
        .map((m) => m[1])
        .sort();
    expect(codes(kotlin)).toEqual(codes(header));
    expect(codes(kotlin).length).toBeGreaterThan(0);
  });
});
