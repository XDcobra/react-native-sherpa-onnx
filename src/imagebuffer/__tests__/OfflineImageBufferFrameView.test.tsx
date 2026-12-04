jest.mock('react-native', () => ({
  codegenNativeComponent: (name: string) => name,
  NativeModules: { SherpaOnnx: {} },
}));

import { OfflineImageBufferFrameView } from '../OfflineImageBufferFrameView';

type El = { type: string; props: Record<string, unknown> };
const render = (props: Record<string, unknown>) =>
  (OfflineImageBufferFrameView as unknown as (p: unknown) => El)(props);

describe('OfflineImageBufferFrameView', () => {
  it('renders the codegen component with defaults', () => {
    const el = render({ buffer: 'img_1' });
    expect(el.type).toBe('SherpaImageBufferFrameView');
    expect(el.props).toMatchObject({
      bufferId: 'img_1',
      frameIndex: 0,
      maxSide: 0,
      resizeMode: 'contain',
    });
  });

  it('accepts an object id source and passes props through', () => {
    const el = render({
      buffer: { bufferId: 'img_2' },
      frameIndex: 3,
      maxSide: 512,
      resizeMode: 'cover',
    });
    expect(el.props).toMatchObject({
      bufferId: 'img_2',
      frameIndex: 3,
      maxSide: 512,
      resizeMode: 'cover',
    });
  });
});
