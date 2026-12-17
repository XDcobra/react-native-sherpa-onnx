import { expectNativeShape } from '../../../test/jest/nativeResultShape';

it('keeps lazy and decoded image metadata on both platforms', () => {
  expectNativeShape('image_frame_cold', {
    index: 2,
    width: 0,
    height: 0,
    byteSize: 0,
    storageKind: 'ram',
    expectedWidth: 60,
    expectedHeight: 80,
    pageNumber: 3,
    dpi: 150,
  });
  expectNativeShape('image_frame_decoded', {
    index: 2,
    width: 60,
    height: 80,
    byteSize: 14400,
    storageKind: 'ram',
    sourceVideoBufferId: 'vid',
    sourcePtsUs: 4294967296,
    sourceFrameIndex: 9,
    decoderProvider: 'decoder',
    decoderTier: 'software',
    decoderOrigin: 'builtin',
  });
});
