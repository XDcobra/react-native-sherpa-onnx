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

/** A module stand-in whose every method throws the New Architecture error. */
export function createOldArchitectureModule<T extends object>(): T {
  return new Proxy({} as T, {
    get(_target, prop) {
      if (prop === 'then') return undefined;
      return () => {
        throw new Error(NEW_ARCHITECTURE_REQUIRED_MESSAGE);
      };
    },
  });
}

/**
 * Never throws (importing the SDK must work in web, SSR and tooling too). On a real
 * old-architecture app, that is: not New Architecture, not Jest, and the native module
 * did resolve (`resolved`), returns a stand-in whose every method throws the clear
 * error on first use. Otherwise returns `module` unchanged.
 */
export function applyArchitectureCheck<T extends object>(
  module: T,
  resolved: boolean,
  g: any = globalThis
): T {
  if (resolved && !isJest(g) && !isNewArchitecture(g)) {
    return createOldArchitectureModule<T>();
  }
  return module;
}
