jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: { cancelSpeakerEmbedding: jest.fn(async () => undefined) },
}));

type Run = (
  instanceId: string,
  signal: AbortSignal,
  call: (id: string) => Promise<string>
) => Promise<string>;

/** The id the first call of a freshly loaded module (a JS reload) uses. */
async function firstIdAfterReload(now: number, random: number) {
  jest.spyOn(Date, 'now').mockReturnValue(now);
  jest.spyOn(Math, 'random').mockReturnValue(random);
  let run: Run = undefined as unknown as Run;
  jest.isolateModules(() => {
    run = require('../cancel').runWithSpeakerEmbeddingCancel;
  });
  let seen = '';
  await run('speaker_1', new AbortController().signal, async (id) => {
    seen = id;
    return id;
  });
  return seen;
}

describe('speaker embedding operation ids', () => {
  afterEach(() => jest.restoreAllMocks());

  it('differ across a JS reload: the counter restarts but the id does not repeat', async () => {
    // A cancel the native registry kept for the old session's id must not
    // hit the new session's first operation of the same engine.
    const before = await firstIdAfterReload(1_700_000_000_000, 0.123456);
    const after = await firstIdAfterReload(1_700_000_005_000, 0.654321);
    expect(before).not.toBe(after);
    expect(before.startsWith('speaker_1_')).toBe(true);
  });

  it('differ between operations of one session', async () => {
    jest.spyOn(Date, 'now').mockReturnValue(1_700_000_000_000);
    jest.spyOn(Math, 'random').mockReturnValue(0.5);
    let run: Run = undefined as unknown as Run;
    jest.isolateModules(() => {
      run = require('../cancel').runWithSpeakerEmbeddingCancel;
    });
    const ids: string[] = [];
    for (let i = 0; i < 3; i++) {
      await run('speaker_1', new AbortController().signal, async (id) => {
        ids.push(id);
        return id;
      });
    }
    expect(new Set(ids).size).toBe(3);
  });
});
