import { expectNativeShape } from '../../../test/jest/nativeResultShape';

it('keeps the document section lists and image buffer metadata', () => {
  const image = { sectionIndex: 1, kind: 'image', href: 'page2.xhtml' };
  expectNativeShape('document_text', {
    format: 'epub',
    sectionCount: 2,
    spatialSpanCount: 1,
    sections: [{ sectionIndex: 0, kind: 'text' }, image],
    imageOnlySections: [image],
  });
  expectNativeShape('document_images', {
    bufferId: 'img',
    format: 'epub',
    frameCount: 2,
  });
});
