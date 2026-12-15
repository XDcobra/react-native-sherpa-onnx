import { DATA_CONSUMER_CALLBACKS, callDataConsumer } from '../consumerCallback';

describe('callDataConsumer', () => {
  it('lists exactly the callbacks that fail the run', () => {
    expect([...DATA_CONSUMER_CALLBACKS].sort()).toEqual([
      'onDocument',
      'onLabeled',
      'onSegment',
      'onVerified',
    ]);
  });

  it('passes the arguments on and ignores a missing callback', () => {
    const cb = jest.fn();
    callDataConsumer('onSegment', cb, { a: 1 });
    expect(cb).toHaveBeenCalledWith({ a: 1 });
    expect(() => callDataConsumer('onSegment', undefined, 1)).not.toThrow();
  });

  it('turns a throw into ORCHESTRATION_CONSUMER_FAILED and keeps the cause', () => {
    const original = new Error('boom');
    let thrown: (Error & { code?: string; cause?: unknown }) | undefined;
    try {
      callDataConsumer('onLabeled', () => {
        throw original;
      });
    } catch (e) {
      thrown = e as Error & { code?: string; cause?: unknown };
    }
    expect(thrown?.code).toBe('ORCHESTRATION_CONSUMER_FAILED');
    expect(thrown?.message).toMatch(/onLabeled threw: boom/);
    expect(thrown?.cause).toBe(original);
  });
});
