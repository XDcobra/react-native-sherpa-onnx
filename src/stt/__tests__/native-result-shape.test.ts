import {
  expectDetectShape,
  expectNativeShape,
  section,
  source,
} from '../../../test/jest/nativeResultShape';

it('keeps the stt detect fields on a hit and a miss', () => {
  expectDetectShape(
    'stt',
    'transducer',
    'qnnEncoder',
    true,
    { isHardwareSpecificUnsupported: false },
    { isHardwareSpecificUnsupported: true }
  );
});

it('keeps the stt init fields', () => {
  expectNativeShape('stt_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'whisper',
    decodingMethod: 'greedy_search',
    detectedModels: [{ type: 'whisper', modelDir: '/m' }],
  });
  expectNativeShape('stt_stream_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
  });
});

it('reports unknown for a blank init model type', () => {
  expectNativeShape('stt_blank_init', {
    success: true,
    executionProvider: 'cpu',
    providerAttempts: [],
    modelType: 'unknown',
    decodingMethod: '',
    detectedModels: [],
  });
});

it('keeps offline and online worker times in integer microseconds', () => {
  expectNativeShape('stt_offline', {
    text: 'hi',
    tokens: ['hi', ''],
    timestampsUs: [16777217, 4294967297],
    durationsUs: [125000, 0],
    lang: 'en',
    emotion: 'happy',
    event: 'speech',
  });
  expectNativeShape('stt_empty', {
    text: null,
    lang: null,
    emotion: null,
    event: null,
    tokens: [],
    timestampsUs: [],
    durationsUs: [],
  });
  expectNativeShape('stt_info', { sampleRate: 16000 });
  expectNativeShape('stt_online', {
    text: 'a b',
    tokens: ['a', ' b'],
    timestampsUs: [0, 16777217],
    startTimeUs: 0,
  });
  expectNativeShape('stt_online_empty', {
    text: null,
    tokens: [],
    timestampsUs: [],
  });
});

it('shares recognition maps and keeps the iOS buffer path direct', () => {
  const path = 'android/src/main/cpp/jni/stt/sherpa-onnx-';
  const offline = section(
    path + 'stt-jni.cpp',
    'namespace {',
    '_nativeSetConfig('
  );
  const online = source(path + 'online-stt-jni.cpp');
  expect(offline).toContain('BuildSttRecognitionJsValue(');
  expect(online).toContain('BuildOnlineSttResultJsValue(');
  expect(online).toContain('BuildOnlineSttInfoJsValue(');
  expect(offline + online).not.toMatch(
    /NewHashMap\(|PutRecognition\(|Put(?:StringList|LongArray|String)\(/
  );
  expect(source('ios/stt/bridge/SherpaOnnx+STT.mm')).toContain(
    'result.durationsUs'
  );
  expect(source('ios/stt/pipeline/SttPipelineWorker.mm')).toContain(
    'result.timestampsUs'
  );
});
