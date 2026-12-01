import {
  codegenNativeComponent,
  type CodegenTypes,
  type HostComponent,
  type ViewProps,
} from 'react-native';

/** Android TextureView variant of the preview; iOS has one view type only. */
export interface NativeProps extends ViewProps {
  /** The preview player to show ("" for none). */
  playerId?: CodegenTypes.WithDefault<string, ''>;
  /** `'contain'` | `'cover'` | `'stretch'`. */
  resizeMode?: CodegenTypes.WithDefault<string, 'contain'>;
}

export default codegenNativeComponent<NativeProps>(
  'SherpaVideoPreviewTextureView'
) as HostComponent<NativeProps>;
