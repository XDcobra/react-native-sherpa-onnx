import { expectNativeShape } from '../../../test/jest/nativeResultShape';

it('keeps PDF text counts and raster buffer metadata', () => {
  expectNativeShape('pdf_text', {
    pageCount: 3,
    pagesWithText: 2,
    spatialSpanCount: 1,
    utf16Length: 3,
  });
  expectNativeShape('pdf_raster', {
    bufferId: 'pdf-pages',
    frameCount: 2,
    kind: 'offlineImageBuffer',
    pageCount: 3,
    state: 'immutable',
    storageKind: 'ram',
    totalBytes: 0,
  });
});
