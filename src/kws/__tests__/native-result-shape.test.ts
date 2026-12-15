import {
  expectNativeShape,
  section,
  source,
} from '../../../test/jest/nativeResultShape';

it('keeps Android and iOS worker hits and 64-bit times', () => {
  expectNativeShape('kws_hit', {
    keyword: 'hello',
    tokens: ['he', 'llo'],
    timestampsUs: [0, 4294967300],
    startUs: 4294967296,
  });
  expectNativeShape('kws_empty', {
    keyword: '',
    tokens: [],
    timestampsUs: [],
    startUs: 0,
  });
});

it('passes the shared hit to Android and keeps direct iOS DTO consumption', () => {
  const jni = section(
    'android/src/main/cpp/jni/kws/sherpa-onnx-kws-jni.cpp',
    '_nativeGetResult(',
    '_nativeResetStream('
  );
  expect(jni).toContain('BuildKwsResultJsValue');
  expect(jni).not.toMatch(/NewHashMap\(|NewLongArray\(|PutString\(/);
  expect(source('ios/kws/pipeline/KwsStreamingPipelineWorker.mm')).toContain(
    'maybeCommitHit(wrapper_->getResult('
  );
});
