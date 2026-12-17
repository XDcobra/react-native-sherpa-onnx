import { expectNativeShape } from '../../../test/jest/nativeResultShape';

it('preserves the clamped and superseded seek results on both platforms', () => {
  expectNativeShape('preview_seek_clamped', {
    status: 'clamped',
    requestedUs: 4294967800,
    actualUs: 4294967300,
  });
  expectNativeShape('preview_seek_superseded', {
    status: 'superseded',
    requestedUs: -1,
    actualUs: 5,
  });
});
