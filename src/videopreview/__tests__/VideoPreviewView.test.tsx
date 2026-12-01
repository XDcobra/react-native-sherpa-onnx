jest.mock('react-native', () => ({
  Platform: { OS: 'android' },
  View: 'View',
  NativeModules: { SherpaOnnx: {} },
  codegenNativeComponent: (name: string) => name,
}));

import { VideoPreviewView } from '../VideoPreviewView';

type El = { type: string; props: Record<string, unknown> };
const render = (props: Record<string, unknown>) =>
  (VideoPreviewView as unknown as (p: unknown) => El)(props);
const player = { playerId: 'p1' };

describe('VideoPreviewView', () => {
  it('renders the codegen surface component with playerId and resizeMode', () => {
    const el = render({ player, style: { flex: 1 } });
    expect(el.type).toBe('SherpaVideoPreviewView');
    expect(el.props.playerId).toBe('p1');
    expect(el.props.resizeMode).toBe('contain');
  });

  it('picks the texture component on Android with androidViewType', () => {
    const el = render({
      player,
      androidViewType: 'textureView',
      resizeMode: 'cover',
    });
    expect(el.type).toBe('SherpaVideoPreviewTextureView');
    expect(el.props.resizeMode).toBe('cover');
  });

  it('renders a plain View without a player', () => {
    expect(render({ player: null }).type).toBe('View');
  });
});
