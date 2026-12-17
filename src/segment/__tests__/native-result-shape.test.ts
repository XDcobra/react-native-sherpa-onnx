import { expectNativeShape } from '../../../test/jest/nativeResultShape';

it('reports the resolved pyannote policy and the offline result shape', () => {
  expectNativeShape('seg_engine_info', {
    attachedBufferId: 'audio',
    domain: 'speech',
    engineId: 'eng',
    policy: {
      checkpointIntervalMs: 0,
      energyThresholdDb: -40,
      evaluator: 'speech_pyannote_segmentation',
      hangoverMs: 300,
      maxLengthChars: 2000,
      maxSegmentMs: 120000,
      minDurationOffMs: 500,
      minDurationOnMs: 300,
      minSegmentMs: 1000,
      modelPath: { kind: 'fs', path: '/model.onnx' },
      punctuationInstanceId: '',
      sentenceBoundary: true,
      silenceThresholdMs: 500,
      vadMinSilenceMs: 250,
      vadMinSpeechMs: 250,
      vadThreshold: 0.5,
      windowShiftRatio: 0.125,
    },
    segmentBufferId: 'seg',
    state: 'active',
    totalSegmentsCommitted: 0,
  });
  expectNativeShape('seg_offline_empty_text', {
    bufferId: 'text',
    kind: 'offlineTextBuffer',
    segmentCount: 0,
    segments: [],
    state: 'immutable',
  });
  expectNativeShape('seg_offline_speech', {
    bufferId: 'seg',
    kind: 'offlineSegmentBuffer',
    segmentCount: 2,
    sourceAudioBufferId: 'audio',
    state: 'immutable',
  });
});
