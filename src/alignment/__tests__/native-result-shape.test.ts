import {
  expectDetectShape,
  expectNativeShape,
  section,
  source,
} from '../../../test/jest/nativeResultShape';

it('keeps the alignment detect fields on a hit and a miss', () => {
  expectDetectShape('align', 'wav2vec2', 'vocab', false);
});

it('keeps the alignment init fields', () => {
  expectNativeShape('align_init', {
    instanceId: 'a',
    hasModel: true,
    vocabPath: '/v',
    executionProvider: 'cpu',
    providerAttempts: [],
  });
  expectNativeShape('align_empty_init', { instanceId: 'a', hasModel: false });
});

it('keeps subtitle seconds, CTC milliseconds and all diagnostics', () => {
  expectNativeShape('align_slice', {
    subtitles: [
      { text: 'one', start: 0, end: 0.5 },
      { text: 'two', start: 0.5, end: 1 },
    ],
    timingMode: 'accurate',
  });
  expectNativeShape('align_empty', { subtitles: [], timingMode: 'accurate' });
  expectNativeShape('align_ctc', {
    tokens: [
      { text: 'word', startMs: 1, endMs: 3 },
      { text: '', startMs: 3, endMs: 4 },
    ],
    consumedTokenCount: 1,
    diagnostics: { ctcBlankRatio: 0.25, framesProcessed: 2 },
  });
  expectNativeShape('align_ctc_empty', {
    tokens: [],
    consumedTokenCount: 0,
    diagnostics: { ctcBlankRatio: 0, framesProcessed: 0 },
  });
});

it('keeps segment payloads separate from the write receipt', () => {
  expectNativeShape('align_written', {
    outputSegmentBufferId: 'seg_off_1',
    segmentsWritten: 2,
  });
  expectNativeShape('align_written_empty', {
    outputSegmentBufferId: 'seg_off_1',
    segmentsWritten: 0,
  });
  expectNativeShape('align_segment', {
    text: 'one',
    timingMode: 'proportional',
    granularity: 'word',
  });
  expectNativeShape('align_vad', {
    text: 'A. B.',
    timingMode: 'vad',
    granularity: 'sentence',
    tokenMetadata: {
      mappingStrategy: 'vadMonotonicWeightDP',
      textUnitCount: 3,
      vadAnchorCount: 3,
      mappedUnitCount: 2,
      unmappedVadAnchorCount: 1,
    },
  });
});

it('builds every alignment result in shared code', () => {
  const kt = source(
    'android/src/main/java/com/sherpaonnx/alignment/facade/SherpaOnnxAlignmentHelper.kt'
  );
  const ios = section(
    'ios/alignment/bridge/SherpaOnnx+Alignment.mm',
    '- (void)alignOfflineTextToAudio:',
    '@end'
  );
  const jni = source(
    'android/src/main/cpp/jni/alignment/sherpa-onnx-alignment-jni.cpp'
  );
  for (const builder of [
    'BuildAlignmentResultValue',
    'BuildForcedCtcResultValue',
    'BuildAlignmentWrittenJsValue',
    'BuildVadAlignmentSegmentJsValue',
  ]) {
    expect(jni).toContain(builder);
    expect(ios).toContain(builder);
  }
  expect(kt).not.toMatch(/ToWritable|Arguments\.create|\bput\w*\("/);
  expect(ios).not.toMatch(
    /resolve\(@\{|addObject:@\{|@"(?:timingMode|tokens|tokenMetadata)"/
  );
  expect(jni).not.toMatch(/NewHashMap\(|Put(?:Int|Double|String)\(/);
  expect(
    ios.match(/@catch \(NSException \*\w+\) \{[^}]+\} @catch \(\.\.\.\)/g)
  ).toHaveLength(4);
});
