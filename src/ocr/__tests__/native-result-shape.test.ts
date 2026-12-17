import {
  expectDetectShape,
  expectNativeShape,
} from '../../../test/jest/nativeResultShape';

it('keeps the ocr detect fields on a hit and a miss', () => {
  expectDetectShape(
    'ocr',
    'ppocr',
    'rec_dict',
    false,
    {
      hasDet: true,
      hasRec: true,
      hasCls: false,
      hasRecYml: false,
      family: 'ppocr',
      sizeTier: 'tiny',
    },
    {
      hasDet: false,
      hasRec: false,
      hasCls: false,
      hasRecYml: false,
      errorMessage: 'missing',
      errorCode: 'OCR_DETECT_FAILED',
    }
  );
});

it('keeps the OCR initialization capabilities and provider metadata', () => {
  expectNativeShape('ocr_init', {
    instanceId: 'ocr-1',
    modelType: 'ppocr',
    tasks: [],
    granularities: ['line'],
    supportsCrop: true,
    producesElements: false,
    executionProvider: 'cpu',
    providerAttempts: [{ provider: 'cpu', outcome: 'created', durationMs: 3 }],
  });
});
