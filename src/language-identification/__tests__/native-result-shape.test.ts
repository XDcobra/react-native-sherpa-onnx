import type { Spec } from '../../NativeSherpaOnnx';
import {
  expectDetectShape,
  expectNativeShape,
  expectSharedResult,
  source,
} from '../../../test/jest/nativeResultShape';

it('keeps Android and iOS identify and labeling keys including explicit null', () => {
  expectNativeShape('slid_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [{ provider: 'cpu', outcome: 'created', durationMs: 3 }],
  } satisfies Awaited<ReturnType<Spec['initializeLanguageId']>>);
  expectNativeShape('slid_identify', {
    lang: 'en',
    audioDurationUs: 500000,
    elapsedMs: 2.5,
  } satisfies Awaited<ReturnType<Spec['identifyLanguageOffline']>>);
  expectNativeShape('slid_empty', {
    lang: '',
    audioDurationUs: 0,
    elapsedMs: 0,
  });
  expectNativeShape('slid_no_speech', {
    labeledCount: 0,
    dominantLanguage: '',
    distribution: {},
    switches: [],
    segments: [],
  });
  expectNativeShape('slid_labels', {
    labeledCount: 3,
    dominantLanguage: 'en',
    distribution: { en: 0.75, fr: 0.25 },
    switches: [
      { atUs: 0, from: null, to: 'en', segmentIndex: 0 },
      { atUs: 750000, from: 'en', to: 'fr', segmentIndex: 2 },
    ],
    segments: [
      {
        segmentIndex: 0,
        lang: 'en',
        startUs: 0,
        endUs: 500000,
        durationUs: 750000,
      },
      {
        segmentIndex: 1,
        lang: '',
        startUs: 500000,
        endUs: 750000,
        durationUs: 250000,
      },
      {
        segmentIndex: 2,
        lang: 'fr',
        startUs: 750000,
        endUs: 1000000,
        durationUs: 250000,
      },
    ],
  } satisfies Awaited<ReturnType<Spec['labelLanguageIdOfflineSegments']>>);
});

it('uses shared init, identify and label builders', () => {
  const kotlin = source(
    'android/src/main/java/com/sherpaonnx/slid/facade/SherpaOnnxLanguageIdHelper.kt'
  );
  const ios = source('ios/slid/bridge/SherpaOnnx+LanguageIdOffline.mm');
  const jni = source('android/src/main/cpp/jni/slid/sherpa-onnx-slid-jni.cpp');
  for (const kind of ['Init', 'Identify', 'Labels']) {
    expectSharedResult(kotlin, ios, jni, 'BuildSlid' + kind + 'JsValue');
  }
});

it('keeps the language-identification detect fields on a hit and a miss', () => {
  expectDetectShape('slid', 'whisper', 'encoder', false);
});
