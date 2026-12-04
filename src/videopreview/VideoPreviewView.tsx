import { View, Platform } from 'react-native';
import type { VideoPreviewViewProps } from './types';
import SurfaceNative from './SherpaVideoPreviewViewNativeComponent';
import TextureNative from './SherpaVideoPreviewTextureViewNativeComponent';

export function VideoPreviewView(props: VideoPreviewViewProps) {
  const {
    player,
    resizeMode = 'contain',
    androidViewType = 'surfaceView',
    style,
    ...rest
  } = props;
  const Native =
    Platform.OS === 'android' && androidViewType === 'textureView'
      ? TextureNative
      : SurfaceNative;
  if (player == null) {
    return <View style={style} {...rest} />;
  }
  return (
    <Native
      playerId={player.playerId}
      resizeMode={resizeMode}
      style={style}
      {...rest}
    />
  );
}
