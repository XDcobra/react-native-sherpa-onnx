import { DownloadError } from '../errors';
import { DEFAULT_REQUEST_TIMEOUT_MS, sourceFetch } from '../fetch';
import type { SourceFetchContext } from '../types';

function makeContext(
  overrides?: Partial<SourceFetchContext>
): SourceFetchContext {
  return {
    sourceId: 'test_source',
    headers: {
      Accept: 'application/json',
    },
    requestPolicy: {
      retries: 0,
      initialDelayMs: 0,
      maxDelayMs: 0,
    },
    ...overrides,
  };
}

describe('sourceFetch', () => {
  const originalFetch = global.fetch;

  afterEach(() => {
    global.fetch = originalFetch;
    jest.resetAllMocks();
  });

  it('returns response on 200', async () => {
    global.fetch = jest
      .fn()
      .mockResolvedValue({ ok: true, status: 200 }) as typeof fetch;

    const result = await sourceFetch('https://example.invalid', makeContext());

    expect(result.attempt).toBe(0);
    expect(result.response.status).toBe(200);
  });

  it('merges headers and injects Authorization from token', async () => {
    const fetchMock = jest
      .fn()
      .mockResolvedValue({ ok: true, status: 200 }) as typeof fetch;
    global.fetch = fetchMock;

    await sourceFetch(
      'https://example.invalid',
      makeContext({
        token: 'abc',
      }),
      {
        headers: {
          'X-Req': '1',
        },
      }
    );

    const mocked = fetchMock as unknown as jest.Mock;
    const init = mocked.mock.calls[0]?.[1] as RequestInit;
    const headers = init.headers as Headers;
    expect(headers.get('Accept')).toBe('application/json');
    expect(headers.get('X-Req')).toBe('1');
    expect(headers.get('Authorization')).toBe('Bearer abc');
  });

  it('maps 401 to DOWNLOAD_SOURCE_AUTH_FAILED', async () => {
    global.fetch = jest
      .fn()
      .mockResolvedValue({ ok: false, status: 401 }) as typeof fetch;

    await expect(
      sourceFetch('https://example.invalid', makeContext())
    ).rejects.toMatchObject({
      code: 'DOWNLOAD_SOURCE_AUTH_FAILED',
    });
  });

  it('does not retry 429 when retries=0', async () => {
    const fetchMock = jest
      .fn()
      .mockResolvedValue({ ok: false, status: 429 }) as typeof fetch;
    global.fetch = fetchMock;

    await expect(
      sourceFetch('https://example.invalid', makeContext())
    ).rejects.toMatchObject({
      code: 'DOWNLOAD_HTTP_STATUS',
    });
    expect(fetchMock).toHaveBeenCalledTimes(1);
  });

  it('retries transient 429 when retries>0', async () => {
    const fetchMock = jest
      .fn()
      .mockResolvedValue({ ok: false, status: 429 }) as typeof fetch;
    global.fetch = fetchMock;

    await expect(
      sourceFetch(
        'https://example.invalid',
        makeContext({
          requestPolicy: {
            retries: 3,
            initialDelayMs: 0,
            maxDelayMs: 0,
          },
        })
      )
    ).rejects.toMatchObject({
      code: 'DOWNLOAD_HTTP_STATUS',
    });

    expect(fetchMock).toHaveBeenCalledTimes(4);
  });

  it('maps transport failures to DOWNLOAD_NETWORK_FAILED', async () => {
    global.fetch = jest
      .fn()
      .mockRejectedValue(new Error('socket hang up')) as typeof fetch;

    await expect(
      sourceFetch('https://example.invalid', makeContext())
    ).rejects.toMatchObject({
      code: 'DOWNLOAD_NETWORK_FAILED',
    });
  });

  it('never includes token in error message', async () => {
    global.fetch = jest
      .fn()
      .mockRejectedValue(new Error('connection failed')) as typeof fetch;

    const token = 'secret_token_value';

    await expect(
      sourceFetch(
        'https://example.invalid',
        makeContext({
          token,
        })
      )
    ).rejects.toBeInstanceOf(DownloadError);

    try {
      await sourceFetch(
        'https://example.invalid',
        makeContext({
          token,
        })
      );
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      expect(message).not.toContain(token);
    }
  });

  describe('timeouts', () => {
    beforeEach(() => jest.useFakeTimers());
    afterEach(() => jest.useRealTimers());

    const never = () => new Promise<Response>(() => {});

    it('removes each backoff listener when the delay elapses', async () => {
      const ac = new AbortController();
      const add = jest.spyOn(ac.signal, 'addEventListener');
      const remove = jest.spyOn(ac.signal, 'removeEventListener');
      global.fetch = jest
        .fn()
        .mockResolvedValueOnce({ ok: false, status: 503 })
        .mockResolvedValueOnce({ ok: true, status: 200 });
      const request = sourceFetch(
        'https://example.invalid',
        makeContext({
          signal: ac.signal,
          requestPolicy: { retries: 1, initialDelayMs: 10, timeoutMs: 0 },
        })
      );
      await jest.advanceTimersByTimeAsync(10);
      await expect(request).resolves.toMatchObject({ attempt: 1 });
      expect(add).toHaveBeenCalledTimes(1);
      expect(remove).toHaveBeenCalledWith('abort', add.mock.calls[0]?.[1]);
    });

    it.each([true, false])(
      'cancels retry without leaving a timer (already aborted: %s)',
      async (early) => {
        const ac = new AbortController();
        const add = jest.spyOn(ac.signal, 'addEventListener');
        const remove = jest.spyOn(ac.signal, 'removeEventListener');
        global.fetch = jest.fn().mockImplementation(async () => {
          if (early) ac.abort();
          return { ok: false, status: 503 };
        });
        const request = sourceFetch(
          'https://example.invalid',
          makeContext({
            signal: ac.signal,
            requestPolicy: { retries: 1, initialDelayMs: 1000, timeoutMs: 0 },
          })
        );
        const failure = request.catch((error: unknown) => error);
        await jest.advanceTimersByTimeAsync(0);
        if (!early) ac.abort();
        expect(await failure).toMatchObject({ code: 'DOWNLOAD_CANCELLED' });
        expect(jest.getTimerCount()).toBe(0);
        expect(global.fetch).toHaveBeenCalledTimes(1);
        if (early) {
          expect(add).not.toHaveBeenCalled();
        } else {
          expect(remove).toHaveBeenCalledWith('abort', add.mock.calls[0]?.[1]);
        }
      }
    );

    it('bounds a never-resolving fetch by default as NETWORK_FAILED', async () => {
      global.fetch = jest.fn(never) as unknown as typeof fetch;
      const p = sourceFetch('https://example.invalid', makeContext());
      const assertion = expect(p).rejects.toMatchObject({
        code: 'DOWNLOAD_NETWORK_FAILED',
      });
      await jest.advanceTimersByTimeAsync(DEFAULT_REQUEST_TIMEOUT_MS);
      await assertion;
      await expect(p).rejects.toBeInstanceOf(DownloadError);
    });

    it('does not time out before the default elapses', async () => {
      global.fetch = jest.fn(never) as unknown as typeof fetch;
      let settled = false;
      sourceFetch('https://example.invalid', makeContext()).catch(() => {
        settled = true;
      });
      await jest.advanceTimersByTimeAsync(DEFAULT_REQUEST_TIMEOUT_MS - 1);
      expect(settled).toBe(false);
      await jest.advanceTimersByTimeAsync(1);
      expect(settled).toBe(true);
    });

    it('honours requestPolicy.timeoutMs override', async () => {
      global.fetch = jest.fn(never) as unknown as typeof fetch;
      const p = sourceFetch(
        'https://example.invalid',
        makeContext({ requestPolicy: { timeoutMs: 500 } })
      );
      const assertion = expect(p).rejects.toMatchObject({
        code: 'DOWNLOAD_NETWORK_FAILED',
      });
      await jest.advanceTimersByTimeAsync(500);
      await assertion;
    });

    it('timeoutMs 0 disables the bound', async () => {
      global.fetch = jest.fn(never) as unknown as typeof fetch;
      let settled = false;
      sourceFetch(
        'https://example.invalid',
        makeContext({ requestPolicy: { timeoutMs: 0 } })
      ).catch(() => {
        settled = true;
      });
      await jest.advanceTimersByTimeAsync(10 * DEFAULT_REQUEST_TIMEOUT_MS);
      expect(settled).toBe(false);
    });

    it('retries after a timeout when retries are configured', async () => {
      global.fetch = jest
        .fn()
        .mockImplementationOnce(never)
        .mockResolvedValueOnce({ ok: true, status: 200 }) as typeof fetch;
      const p = sourceFetch(
        'https://example.invalid',
        makeContext({
          requestPolicy: {
            timeoutMs: 100,
            retries: 1,
            initialDelayMs: 10,
            maxDelayMs: 10,
          },
        })
      );
      await jest.advanceTimersByTimeAsync(200);
      await expect(p).resolves.toMatchObject({ attempt: 1 });
    });

    it('keeps user aborts as CANCELLED', async () => {
      const ac = new AbortController();
      global.fetch = jest.fn(
        (_u: string, init?: RequestInit) =>
          new Promise<Response>((_res, rej) => {
            init?.signal?.addEventListener('abort', () => {
              const e = new Error('aborted');
              e.name = 'AbortError';
              rej(e);
            });
          })
      ) as unknown as typeof fetch;
      const p = sourceFetch(
        'https://example.invalid',
        makeContext({ signal: ac.signal })
      );
      const assertion = expect(p).rejects.toMatchObject({
        code: 'DOWNLOAD_CANCELLED',
      });
      ac.abort();
      await assertion;
    });
  });
});
