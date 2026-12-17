import {
  isNewArchitecture,
  needsOldArchitectureStandIn,
} from '../assertNewArchitecture';

describe('architecture check', () => {
  it('detects the architecture', () => {
    expect(isNewArchitecture({})).toBe(false);
    expect(isNewArchitecture({ RN$Bridgeless: false })).toBe(false);
    expect(isNewArchitecture({ __turboModuleProxy: () => null })).toBe(true);
    expect(isNewArchitecture({ RN$Bridgeless: true })).toBe(true);
  });

  it('needs the old-architecture stand-in only for a resolved module on the old architecture', () => {
    expect(needsOldArchitectureStandIn(true, {})).toBe(true);
    expect(needsOldArchitectureStandIn(true, { RN$Bridgeless: true })).toBe(
      false
    );
    expect(
      needsOldArchitectureStandIn(true, { __turboModuleProxy: () => null })
    ).toBe(false);
  });

  it('never asks for it when the module did not resolve (web, SSR, tooling)', () => {
    expect(needsOldArchitectureStandIn(false, {})).toBe(false);
  });

  it('is skipped under Jest for the real globals', () => {
    expect(needsOldArchitectureStandIn(true)).toBe(false);
  });
});

describe('importing NativeSherpaOnnx', () => {
  it('does not throw without native globals', () => {
    jest.isolateModules(() => {
      jest.doMock('react-native', () => ({
        TurboModuleRegistry: {
          getEnforcing: () => {
            throw new Error('no module');
          },
        },
      }));
      expect(() => require('../NativeSherpaOnnx')).not.toThrow();
    });
  });
});
