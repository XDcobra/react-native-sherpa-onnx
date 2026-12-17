import {
  assertNewArchitecture,
  isNewArchitecture,
  NEW_ARCHITECTURE_REQUIRED_MESSAGE,
} from '../assertNewArchitecture';

describe('assertNewArchitecture', () => {
  it('throws the clear error on the old architecture', () => {
    expect(() => assertNewArchitecture({})).toThrow(
      NEW_ARCHITECTURE_REQUIRED_MESSAGE
    );
    expect(isNewArchitecture({ RN$Bridgeless: false })).toBe(false);
  });

  it('accepts bridge-mode New Architecture (turbo module proxy)', () => {
    expect(() =>
      assertNewArchitecture({ __turboModuleProxy: () => null })
    ).not.toThrow();
  });

  it('accepts bridgeless mode', () => {
    expect(() => assertNewArchitecture({ RN$Bridgeless: true })).not.toThrow();
  });
});
