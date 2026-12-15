import { expectDetectShape } from '../../../test/jest/nativeResultShape';

it('keeps the detect detect fields on a hit and a miss', () => {
  expectDetectShape(
    'unified',
    'transducer',
    'encoder',
    true,
    { matched: true, category: 'stt', qnn: { inputFrames: '30' } },
    { matched: false }
  );
});
