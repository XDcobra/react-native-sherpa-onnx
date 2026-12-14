import {
  mapNativeError,
  matchNativeCode,
  moduleCodeOf,
  nativeErrorCode,
  nativeErrorMessage,
} from '../nativeErrors';

describe('nativeErrors', () => {
  it('reads a non-empty string code only', () => {
    expect(nativeErrorCode({ code: 'PDF_X' })).toBe('PDF_X');
    expect(nativeErrorCode({ code: '  ' })).toBeUndefined();
    expect(nativeErrorCode({ code: 7 })).toBeUndefined();
    expect(nativeErrorCode(null)).toBeUndefined();
    expect(nativeErrorCode('PDF_X')).toBeUndefined();
  });

  it('reads the message of an Error, an object and anything else', () => {
    expect(nativeErrorMessage(new Error('boom'))).toBe('boom');
    expect(nativeErrorMessage({ message: 'obj' })).toBe('obj');
    expect(nativeErrorMessage(42)).toBe('42');
  });

  it('matches a code by prefix or by catalog set', () => {
    expect(moduleCodeOf('PDF_X', { prefix: 'PDF_' })).toBe('PDF_X');
    expect(moduleCodeOf('DOC_X', { prefix: 'PDF_' })).toBeUndefined();
    expect(moduleCodeOf('A_B', { codes: new Set(['A_B']) })).toBe('A_B');
    expect(moduleCodeOf('A_C', { codes: new Set(['A_B']) })).toBeUndefined();
    expect(moduleCodeOf(undefined, { prefix: 'PDF_' })).toBeUndefined();
  });

  it('finds a known code in the message only when asked to', () => {
    const known = new Set(['DOC_NO_TEXT']);
    const err = new Error('failed: DOC_NO_TEXT here');
    expect(matchNativeCode(err, { knownCodes: known })).toBeUndefined();
    expect(
      matchNativeCode(err, { knownCodes: known, matchMessage: true })
    ).toBe('DOC_NO_TEXT');
  });

  it('maps a native rejection onto an sdkError with cause and userInfo', () => {
    const native = Object.assign(new Error('no memory'), {
      code: 'ALIGN_OOM',
      userInfo: { provider: 'cpu' },
    });
    const mapped = mapNativeError(native, {
      knownCodes: new Set(['ALIGN_OOM']),
      fallbackCode: 'ALIGN_UNKNOWN',
    });
    expect(mapped.code).toBe('ALIGN_OOM');
    expect(mapped.message).toBe('ALIGN_OOM: no memory');
    expect((mapped as Error & { cause?: unknown }).cause).toBe(native);
    expect(mapped.userInfo).toEqual({ provider: 'cpu' });
  });

  it('falls back and rewrites the message', () => {
    const mapped = mapNativeError(new Error('odd'), {
      prefix: 'PDF_',
      fallbackCode: 'PDF_FAILED',
      rewriteMessage: (code, message) => `${message} (${code})`,
    });
    expect(mapped.code).toBe('PDF_FAILED');
    expect(mapped.message).toBe('PDF_FAILED: odd (PDF_FAILED)');
  });
});
