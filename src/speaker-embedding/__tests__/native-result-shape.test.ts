import type { Spec } from '../../NativeSherpaOnnx';
import {
  expectDetectShape,
  expectNativeShape,
  expectSharedResult,
  section,
  source,
} from '../../../test/jest/nativeResultShape';

const kt =
  'android/src/main/java/com/sherpaonnx/speakerembedding/facade/SherpaOnnxSpeakerEmbeddingHelper.kt';
const ios =
  'ios/speaker-embedding/bridge/SherpaOnnx+SpeakerEmbeddingInference.mm';
const jni =
  'android/src/main/cpp/jni/speaker-embedding/sherpa-onnx-speaker-embedding-jni.cpp';

it('enrollment returns one flat array even when adding the speaker fails', () => {
  expectNativeShape('speaker_enroll', {
    ok: true,
    embeddings: [0.125, -0.5, 0.25, 1],
  } satisfies Awaited<ReturnType<Spec['enrollSpeakerOffline']>>);
  expectNativeShape('speaker_enroll_failed', {
    ok: false,
    embeddings: [0.125, -0.5],
  });
  expectNativeShape('speaker_enroll_empty', { ok: false, embeddings: [] });
  expectNativeShape('speaker_add', {
    ok: true,
  } satisfies Awaited<ReturnType<Spec['speakerEmbeddingManagerAdd']>>);
});

it('only enrollment requests the packed rows from manager add', () => {
  const add = section(jni, '_nativeManagerAdd(', '_nativeManagerRemove(');
  expect(source(ios)).not.toMatch(/FloatVectorToNSArray\(/);
  for (const [method, next, include] of [
    ['enrollSpeakerOffline', 'stopExtractorUses', true],
    ['speakerEmbeddingManagerAdd', 'speakerEmbeddingManagerRemove', false],
  ] as const) {
    const kotlin = section(kt, 'fun ' + method + '(', 'fun ' + next + '(');
    const objc = section(
      ios,
      '- (void)' + method + ':',
      include
        ? '- (void)labelSpeakerIdentificationOfflineSegments:'
        : '- (void)' + next + ':'
    );
    expect(kotlin).toContain('includeEmbeddings = ' + include);
    expect(kotlin).toContain('JniWritables.soValueMap(');
    expect(kotlin).not.toMatch(/pushDouble\(|"embeddings"/);
    expect(objc).not.toContain('@"embeddings"');
    expectSharedResult(kotlin, objc, add, 'BuildSpeakerManagerAddJsValue');
  }
});

it('keeps ordered numbers, empty ranges and a present null on lookup misses', () => {
  expectNativeShape('speaker_compute', {
    embedding: [0.125, -0.5, 1],
  } satisfies Awaited<ReturnType<Spec['computeSpeakerEmbeddingOffline']>>);
  expectNativeShape('speaker_empty', { embedding: [] });
  expectNativeShape('speaker_get', { embedding: [0.25, -1] });
  expectNativeShape('speaker_get_empty', { embedding: [] });
  expectNativeShape('speaker_missing', {
    embedding: null,
  } satisfies Awaited<ReturnType<Spec['speakerEmbeddingManagerGetEmbedding']>>);
});

it('uses the same packed builder for both computes and manager lookup', () => {
  const compute = section(
    jni,
    '_nativeComputeEmbedding(',
    '_nativeHasExtractor('
  );
  expect(compute.match(/return ComputeValue\(/g)).toHaveLength(3);
  expect(source(jni)).not.toMatch(/ComputeResultMap\(|NewFloatArray\(/);
  for (const [method, next, native] of [
    [
      'computeSpeakerEmbeddingOffline',
      'cancelSpeakerEmbedding',
      section(jni, 'so::Value ComputeValue(', '}  // namespace') + compute,
    ],
    [
      'speakerEmbeddingManagerGetEmbedding',
      'destroySpeakerEmbeddingManager',
      section(jni, '_nativeManagerGetEmbedding(', '_nativeDestroyManager('),
    ],
  ] as const) {
    const kotlin = section(kt, 'fun ' + method + '(', 'fun ' + next + '(');
    const objc = section(
      ios,
      '- (void)' + method + ':',
      '- (void)' + next + ':'
    );
    expect(kotlin).toContain('JniWritables.soValueMap(');
    expect(objc).not.toMatch(/FloatVectorToNSArray\(|@"embedding"/);
    expectSharedResult(kotlin, objc, native, 'BuildSpeakerEmbeddingJsValue');
  }
});

it('keeps the speaker-embedding detect fields on a hit and a miss', () => {
  expectDetectShape('speaker', 'wespeaker', 'model', false);
});

it('keeps the speaker-embedding init fields', () => {
  expectNativeShape('speaker_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    dim: 192,
    modelType: 'wespeaker',
  });
  expectNativeShape('speaker_manager_init', { success: true });
});

it('reports unknown for a blank init model type', () => {
  expectNativeShape('speaker_empty_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'unknown',
    dim: 192,
  });
});
