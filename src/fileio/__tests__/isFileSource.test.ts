import {
  isConcreteFileSource,
  isFileSource,
  isValidFileSource,
} from '../isFileSource';

const auto = { kind: 'auto', path: 'm', tryOrder: ['fs'] };

describe('isFileSource', () => {
  it('is structural: any object with a string kind', () => {
    expect(isFileSource({ kind: 'fs' })).toBe(true);
    expect(isFileSource(auto)).toBe(true);
    expect(isFileSource({ kind: 1 })).toBe(false);
    expect(isFileSource('/x')).toBe(false);
    expect(isFileSource(null)).toBe(false);
    expect(isFileSource([])).toBe(false);
  });
});

describe('isConcreteFileSource', () => {
  it('accepts concrete kinds and rejects auto / unknown kinds', () => {
    for (const kind of ['fs', 'app', 'contentUri', 'securityScoped', 'pad']) {
      expect(isConcreteFileSource({ kind })).toBe(true);
    }
    expect(isConcreteFileSource(auto)).toBe(false);
    expect(isConcreteFileSource({ kind: 'nope' })).toBe(false);
    expect(isConcreteFileSource(null)).toBe(false);
  });
});

describe('isValidFileSource', () => {
  it('checks the fields each kind needs', () => {
    expect(isValidFileSource({ kind: 'fs', path: '/a' })).toBe(true);
    expect(isValidFileSource({ kind: 'fs', path: '  ' })).toBe(false);
    expect(isValidFileSource({ kind: 'app', base: 'cache', path: 'a' })).toBe(
      true
    );
    expect(isValidFileSource({ kind: 'app', base: 'nope', path: 'a' })).toBe(
      false
    );
    expect(isValidFileSource({ kind: 'contentUri', uri: 'content://x' })).toBe(
      true
    );
    expect(isValidFileSource({ kind: 'securityScoped', uri: '' })).toBe(false);
    expect(isValidFileSource({ kind: 'pad', packName: 'p', path: 'a' })).toBe(
      true
    );
    expect(isValidFileSource({ kind: 'pad', path: 'a' })).toBe(false);
    expect(isValidFileSource(auto)).toBe(false);
  });
});
