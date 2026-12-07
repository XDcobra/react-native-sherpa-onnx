import SherpaOnnx from '../../NativeSherpaOnnx';
import { buildDebugOomInjectionSpec } from '../debugOomInjection';
import { getDebugOomInjection, setDebugOomInjection } from '../index';

const native = SherpaOnnx as unknown as {
  setDebugOomInjection: jest.Mock;
  getDebugOomInjection: jest.Mock;
};

beforeEach(() => {
  native.setDebugOomInjection = jest.fn(async () => true);
  native.getDebugOomInjection = jest.fn(async () => '');
});

describe('buildDebugOomInjectionSpec', () => {
  it('defaults the phase to run', () => {
    expect(buildDebugOomInjectionSpec({ module: 'stt' })).toBe('stt:run');
  });

  it('maps init, run and both', () => {
    expect(
      buildDebugOomInjectionSpec([
        { module: 'stt', phase: 'init' },
        { module: 'vad', phase: 'both' },
        { module: 'all' },
      ])
    ).toBe('stt:init,vad:run,vad:init,all:run');
  });

  it('maps an empty list to an empty spec', () => {
    expect(buildDebugOomInjectionSpec([])).toBe('');
  });

  it('rejects an unknown module with a coded error', () => {
    expect(() =>
      buildDebugOomInjectionSpec({ module: 'nope' as never })
    ).toThrow(
      expect.objectContaining({
        code: 'DIAGNOSTICS_OOM_INJECTION_INVALID_ARGUMENT',
      })
    );
  });

  it('rejects an unknown phase with a coded error', () => {
    expect(() =>
      buildDebugOomInjectionSpec({ module: 'stt', phase: 'later' as never })
    ).toThrow(
      expect.objectContaining({
        code: 'DIAGNOSTICS_OOM_INJECTION_INVALID_ARGUMENT',
      })
    );
  });
});

describe('setDebugOomInjection', () => {
  it('sends the spec to native and returns availability', async () => {
    expect(await setDebugOomInjection({ module: 'kws', phase: 'init' })).toBe(
      true
    );
    expect(native.setDebugOomInjection).toHaveBeenCalledWith('kws:init');
  });

  it('accepts the ocr module that the native injection names', async () => {
    expect(await setDebugOomInjection({ module: 'ocr', phase: 'init' })).toBe(
      true
    );
    expect(native.setDebugOomInjection).toHaveBeenCalledWith('ocr:init');
  });

  it('sends null to clear the override', async () => {
    await setDebugOomInjection(null);
    expect(native.setDebugOomInjection).toHaveBeenCalledWith(null);
  });

  it('returns false as native reports it in a release build', async () => {
    native.setDebugOomInjection.mockResolvedValue(false);
    expect(await setDebugOomInjection({ module: 'stt' })).toBe(false);
  });

  it('does not call native for an invalid module', async () => {
    await expect(
      setDebugOomInjection({ module: 'x' as never })
    ).rejects.toMatchObject({
      code: 'DIAGNOSTICS_OOM_INJECTION_INVALID_ARGUMENT',
    });
    expect(native.setDebugOomInjection).not.toHaveBeenCalled();
  });
});

describe('getDebugOomInjection', () => {
  it('maps an empty spec to null', async () => {
    expect(await getDebugOomInjection()).toBeNull();
  });

  it('returns the active spec', async () => {
    native.getDebugOomInjection.mockResolvedValue('stt:init');
    expect(await getDebugOomInjection()).toBe('stt:init');
  });
});
