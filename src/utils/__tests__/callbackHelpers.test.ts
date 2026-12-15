import { assertCallbackOption } from '../assertCallbackOption';
import { dispatchSafely } from '../dispatchSafely';

describe('assertCallbackOption', () => {
  it('accepts a function, null and undefined', () => {
    expect(() =>
      assertCallbackOption(() => {}, 'X', 'options.cb')
    ).not.toThrow();
    expect(() =>
      assertCallbackOption(undefined, 'X', 'options.cb')
    ).not.toThrow();
    expect(() => assertCallbackOption(null, 'X', 'options.cb')).not.toThrow();
  });

  it('throws a coded error naming the option for anything else', () => {
    expect(() =>
      assertCallbackOption('nope', 'X_INVALID', 'options.cb')
    ).toThrow(
      expect.objectContaining({
        code: 'X_INVALID',
        message: expect.stringContaining('options.cb must be a function'),
      })
    );
    expect(() => assertCallbackOption(1, 'X', 'options.cb')).toThrow();
    expect(() => assertCallbackOption({}, 'X', 'options.cb')).toThrow();
  });
});

describe('dispatchSafely', () => {
  it('delivers the event and reports success', () => {
    const cb = jest.fn();
    expect(dispatchSafely(cb, { a: 1 })).toBe(true);
    expect(cb).toHaveBeenCalledWith({ a: 1 });
  });

  it('swallows a throwing listener and lets the next one run', () => {
    const bad = jest.fn(() => {
      throw new Error('boom');
    });
    const good = jest.fn();
    for (const cb of [bad, good]) dispatchSafely(cb, 1);
    expect(bad).toHaveBeenCalled();
    expect(good).toHaveBeenCalledWith(1);
    expect(dispatchSafely(bad, 1)).toBe(false);
  });
});
