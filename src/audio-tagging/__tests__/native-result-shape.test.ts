import type { Spec } from '../../NativeSherpaOnnx';
import {
  expectDetectShape,
  expectNativeShape,
  expectSharedResult,
  section,
} from '../../../test/jest/nativeResultShape';

it('keeps Android and iOS event keys, order and empty results', () => {
  expectNativeShape('tag_compute', {
    events: [
      { name: 'Speech', index: 3, prob: 0.75 },
      { name: '', index: 0, prob: 0.125 },
    ],
    topK: 2,
    audioDurationUs: 500000,
    elapsedMs: 2.5,
  } satisfies Awaited<ReturnType<Spec['tagAudioOffline']>>);
  expectNativeShape('tag_empty', {
    events: [],
    topK: 5,
    audioDurationUs: 0,
    elapsedMs: 0,
  });
});

it('builds events once and removes the JNI success flag', () => {
  const kotlin = section(
    'android/src/main/java/com/sherpaonnx/audiotagging/facade/SherpaOnnxAudioTaggingHelper.kt',
    'fun tagAudioOffline(',
    'fun destroyAudioTagging('
  );
  expectSharedResult(
    kotlin,
    section(
      'ios/audio-tagging/bridge/SherpaOnnx+AudioTagging.mm',
      '- (void)tagAudioOffline:',
      '- (void)destroyAudioTagging:'
    ),
    section(
      'android/src/main/cpp/jni/audio_tagging/sherpa-onnx-audio-tagging-jni.cpp',
      'jobject TagResult(',
      '}  // namespace'
    ),
    'BuildAudioTaggingJsValue'
  );
});

it('keeps the audio-tagging detect fields on a hit and a miss', () => {
  expectDetectShape('tag', 'ced', 'labels', false);
});

it('keeps the audio-tagging init fields', () => {
  expectNativeShape('tag_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'ced',
    topK: 5,
  });
});

it('reports unknown for a blank init model type', () => {
  expectNativeShape('tag_blank_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'unknown',
    topK: 5,
  });
});
