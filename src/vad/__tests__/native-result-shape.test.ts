import type { Spec } from '../../NativeSherpaOnnx';
import {
  expectDetectShape,
  expectNativeShape,
  expectSharedResult,
  section,
  source,
} from '../../../test/jest/nativeResultShape';

it('keeps Android and iOS provider-only init and offline stats', () => {
  expectNativeShape('vad_init', {
    executionProvider: 'cpu',
    providerAttempts: [],
  } satisfies Awaited<ReturnType<Spec['initializeVad']>>);
  expectNativeShape('vad_run', {
    chunksProcessed: 4,
    unitsRead: 2000,
    unitsWritten: 2,
    segmentCount: 2,
    speechDurationUs: 75000,
  } satisfies Awaited<ReturnType<Spec['runVadOffline']>>);
  expectNativeShape('vad_empty', {
    chunksProcessed: 1,
    unitsRead: 16,
    unitsWritten: 0,
    segmentCount: 0,
    speechDurationUs: 0,
  });
});

it('uses shared builders for VAD init and offline stats', () => {
  const kt =
    'android/src/main/java/com/sherpaonnx/vad/facade/SherpaOnnxVadHelper.kt';
  const ios = 'ios/vad/bridge/SherpaOnnx+VAD.mm';
  const jni = 'android/src/main/cpp/jni/vad/sherpa-onnx-vad-jni.cpp';
  const init = section(kt, 'fun initializeVad(', 'fun startVadPipeline(');
  expectSharedResult(
    init,
    section(ios, '- (void)initializeVad:', '- (void)startVadPipeline:'),
    section(jni, '_nativeInitialize(', '_nativeInstanceInfo('),
    'BuildVadInitJsValue'
  );
  const run = section(
    kt,
    'fun runVadOffline(',
    'private fun appendSegmentRecord('
  );
  expectSharedResult(
    run,
    section(ios, '- (void)runVadOffline:', '- (void)flushVad:'),
    section(jni, '_nativeRunOffline(', '_nativeUnload('),
    'BuildVadRunJsValue'
  );
  expect(source(jni)).not.toMatch(/\bSegmentList\(/);
});

it('keeps the vad detect fields on a hit and a miss', () => {
  expectDetectShape('vad', 'silero_vad', 'model', true);
});
