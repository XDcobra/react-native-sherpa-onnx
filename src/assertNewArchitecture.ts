/**
 * The SDK is TurboModule/Fabric only (React Native >= 0.81). The New Architecture exposes
 * `global.__turboModuleProxy` on the New Architecture (bridge mode) and
 * `global.RN$Bridgeless === true` in bridgeless mode (the only mode from 0.82). Neither present means the old architecture.
 */
export const NEW_ARCHITECTURE_REQUIRED_MESSAGE =
  'react-native-sherpa-onnx requires the React Native New Architecture, but the old architecture is active. ' +
  'It is the default from React Native 0.76; enable it with newArchEnabled=true in android/gradle.properties ' +
  'and RCT_NEW_ARCH_ENABLED=1 for pod install. The old architecture is not supported.';

export function isNewArchitecture(g: any = globalThis): boolean {
  return g.__turboModuleProxy != null || g.RN$Bridgeless === true;
}

function isJest(g: any): boolean {
  return (
    g === globalThis &&
    typeof process !== 'undefined' &&
    process.env?.JEST_WORKER_ID != null
  );
}

/**
 * True on a real old-architecture app: not New Architecture, not Jest, and the native module
 * did resolve (`resolved`). The caller then swaps the module for a stand-in whose every method
 * throws {@link NEW_ARCHITECTURE_REQUIRED_MESSAGE} on first use. Never throws itself: importing
 * the SDK must work in web, SSR and tooling too.
 */
export function needsOldArchitectureStandIn(
  resolved: boolean,
  g: any = globalThis
): boolean {
  return resolved && !isJest(g) && !isNewArchitecture(g);
}
