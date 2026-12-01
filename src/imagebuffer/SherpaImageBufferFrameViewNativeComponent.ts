import {
  codegenNativeComponent,
  type CodegenTypes,
  type HostComponent,
  type ViewProps,
} from 'react-native';

export interface NativeProps extends ViewProps {
  /** Offline ImageBuffer id, or a finished live (`img_live_*`) id ("" for none). */
  bufferId?: CodegenTypes.WithDefault<string, ''>;
  /** Frame index. */
  frameIndex?: CodegenTypes.WithDefault<CodegenTypes.Int32, 0>;
  /** Display downsample of the longest edge (`<= 0` = full frame). */
  maxSide?: CodegenTypes.WithDefault<CodegenTypes.Int32, 0>;
  /** `'contain'` | `'cover'` | `'stretch'`. */
  resizeMode?: CodegenTypes.WithDefault<string, 'contain'>;
}

export default codegenNativeComponent<NativeProps>(
  'SherpaImageBufferFrameView'
) as HostComponent<NativeProps>;
