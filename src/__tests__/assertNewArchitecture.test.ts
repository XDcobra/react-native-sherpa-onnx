import {
  applyArchitectureCheck,
  isNewArchitecture,
  NEW_ARCHITECTURE_REQUIRED_MESSAGE,
} from '../assertNewArchitecture';

describe('architecture check', () => {
  const mod = { ping: () => 'pong' };

  it('detects the architecture', () => {
    expect(isNewArchitecture({})).toBe(false);
    expect(isNewArchitecture({ RN$Bridgeless: false })).toBe(false);
    expect(isNewArchitecture({ __turboModuleProxy: () => null })).toBe(true);
    expect(isNewArchitecture({ RN$Bridgeless: true })).toBe(true);
  });

  it('old architecture with a resolved module: every method throws the clear error', () => {
    const m: any = applyArchitectureCheck(mod, true, {});
    expect(m).not.toBe(mod);
    expect(() => m.ping()).toThrow(NEW_ARCHITECTURE_REQUIRED_MESSAGE);
    expect(m.then).toBeUndefined();
  });

  it('new architecture returns the module directly', () => {
    expect(applyArchitectureCheck(mod, true, { RN$Bridgeless: true })).toBe(
      mod
    );
    expect(
      applyArchitectureCheck(mod, true, { __turboModuleProxy: () => null })
    ).toBe(mod);
  });

  it('never throws when the module did not resolve (web, SSR, tooling)', () => {
    expect(() => applyArchitectureCheck(mod, false, {})).not.toThrow();
    expect(applyArchitectureCheck(mod, false, {})).toBe(mod);
  });

  it('is skipped under Jest for the real globals', () => {
    expect(applyArchitectureCheck(mod, true)).toBe(mod);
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
