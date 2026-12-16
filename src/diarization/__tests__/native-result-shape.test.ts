import type { Spec } from '../../NativeSherpaOnnx';
import {
  expectDetectShape,
  expectNativeShape,
  expectSharedResult,
  section,
  source,
} from '../../../test/jest/nativeResultShape';

const segments = [
  { start: 0.25, end: 1.5, speaker: 1 },
  { start: 1.5, end: 2, speaker: 0 },
];

it('keeps the inline timeline distinct from the written segment count', () => {
  const result = {
    success: true,
    numSpeakers: 2,
    sampleRate: 16000,
    speakersPerFrame: [0, 2, 1],
  };
  expectNativeShape('diar_process', {
    ...result,
    segments: [{ ...segments[0]!, confidence: -1 }, segments[1]!],
  } satisfies Awaited<ReturnType<Spec['reclusterDiarization']>>);
  expectNativeShape('diar_written', {
    ...result,
    segments: [],
    segmentCount: 2,
  } satisfies Awaited<ReturnType<Spec['diarizeOffline']>>);
  const empty = { success: true, segments: [], numSpeakers: 0 };
  expectNativeShape('diar_empty', { ...empty, sampleRate: 0 });
  expectNativeShape('diar_written_empty', {
    ...empty,
    segmentCount: 0,
    sampleRate: 8000,
  });
});

it('keeps feed and flush success, errors and ordered segments', () => {
  expectNativeShape('diar_feed', {
    success: true,
    segments,
  } satisfies Awaited<ReturnType<Spec['feedStreamingDiarization']>>);
  expectNativeShape('diar_feed_empty', { success: true, segments: [] });
  expectNativeShape('diar_feed_error', {
    success: false,
    segments: [],
    error: 'failed',
    errorCode: 'DIARIZATION_FAILED',
  } satisfies Awaited<ReturnType<Spec['flushStreamingDiarization']>>);
});

it('preserves cluster order and both levels of empty arrays', () => {
  expectNativeShape('diar_clusters', [
    { speaker: 2, embedding: [0.5, 0, -0.25] },
    { speaker: 0, embedding: [] },
  ] satisfies Awaited<ReturnType<Spec['getDiarizationClusterEmbeddings']>>);
  expectNativeShape('diar_clusters_empty', []);
});

it('rejects a cancelled queued run before either worker acquires PCM', () => {
  const android = section(
    'android/src/main/cpp/jni/diarization/sherpa-onnx-diarization-jni.cpp',
    '_nativeProcessDiarizationFromBuffer(',
    'JniAcquireOfflineInputOrThrow('
  );
  const ios = section(
    'ios/diarization/bridge/SherpaOnnx+DiarizationOffline.mm',
    'dispatch_async(SherpaOnnxInstanceQueue(@"diarization", instanceId)',
    'so_acquire_offline_input('
  );
  expect(android).toMatch(
    /if\s*\(run->IsStopped\(\)\)\s*\{\s*sherpaonnx::JniThrowCoded\(env, "DIARIZATION_CANCELLED"[^;]*;\s*return nullptr;/
  );
  expect(ios).toMatch(
    /if\s*\(runGuard->IsStopped\(\)\)\s*\{\s*reject\(@"DIARIZATION_CANCELLED"[^;]*;\s*return;/
  );
});

it('keeps hand-built process, feed and cluster rows out of the bridges', () => {
  const kt =
    'android/src/main/java/com/sherpaonnx/diarization/facade/SherpaOnnxDiarizationHelper.kt';
  const offline = 'ios/diarization/bridge/SherpaOnnx+DiarizationOffline.mm';
  const stream = 'ios/diarization/bridge/SherpaOnnx+DiarizationStreaming.mm';
  const jni =
    'android/src/main/cpp/jni/diarization/sherpa-onnx-diarization-jni.cpp';
  expect(source(kt)).not.toMatch(
    /process(?:Feed)?ResultToWritable|putArray\("(?:embedding|speakersPerFrame)"/
  );
  expect(source(offline) + source(stream)).not.toMatch(
    /(?:Process|Feed)ResultToDict|@"(?:embedding|speakersPerFrame)"/
  );
  expect(source(jni)).not.toMatch(
    /DiarizationProcessResultToJava|SegmentListToArrayList|StreamingFeedResultToHashMap|NewFloatArray\(/
  );
  expectSharedResult(
    section(kt, 'fun diarizeOffline(', 'fun getDiarizationClusterEmbeddings('),
    section(
      offline,
      '- (void)diarizeOffline:',
      '- (void)getDiarizationClusterEmbeddings:'
    ),
    section(
      jni,
      '_nativeProcessDiarizationFromBuffer(',
      '_nativeGetClusterEmbeddings('
    ),
    'BuildDiarizationProcessJsValue'
  );
  expectSharedResult(
    section(
      kt,
      'fun feedStreamingDiarization(',
      'fun resetStreamingDiarization('
    ),
    section(
      stream,
      '- (void)feedStreamingDiarization:',
      '- (void)resetStreamingDiarization:'
    ),
    section(
      jni,
      '_nativeFeedStreamingDiarization(',
      '_nativeResetStreamingDiarization('
    ),
    'BuildDiarizationFeedJsValue'
  );
  const cluster = section(
    kt,
    'fun getDiarizationClusterEmbeddings(',
    'fun cancelDiarization('
  );
  expect(cluster).toContain('JniWritables.soValueMapArray(');
  expect(cluster).not.toMatch(/Arguments\.create|pushDouble\(/);
  const apple = section(
    offline,
    '- (void)getDiarizationClusterEmbeddings:',
    '- (void)cancelDiarization:'
  );
  const android = section(
    jni,
    '_nativeGetClusterEmbeddings(',
    '_nativeCancelDiarization('
  );
  expect(apple).toContain('SoValueToObjC(');
  expect(apple).not.toMatch(/addObject:|NSMutableArray/);
  expect(android).not.toMatch(/NewObject\(|NewHashMap\(/);
  for (const code of [apple, android]) {
    expect(code).toContain('BuildDiarizationClusterEmbeddingsJsValue');
  }
});

it('keeps the diarization detect fields on a hit and a miss', () => {
  expectDetectShape('diar', 'sortformer', 'metadata', true);
});

it('keeps the diarization init fields', () => {
  expectNativeShape('diar_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [
      {
        provider: 'cpu',
        model: 'segmentation',
        outcome: 'created',
        durationMs: 3.0,
      },
      {
        provider: 'cpu',
        model: 'embedding',
        outcome: 'created',
        durationMs: 3.0,
      },
    ],
    sampleRate: 16000,
  });
  expectNativeShape('diar_stream_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    sampleRate: 16000,
    maxSpeakers: 4,
    feedSamples: 320,
    strideSamples: 160,
    latencySeconds: 0.25,
  });
});
