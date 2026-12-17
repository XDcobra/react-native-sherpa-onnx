jest.mock('react-native', () => {
  const mockNative = {
    createEmptyLiveAudioBuffer: jest.fn(),
    releasePipelineAudioBuffer: jest.fn(),
    resumeMicToLiveAudioBuffer: jest.fn(),
    pauseMicToLiveAudioBuffer: jest.fn(),
    getMicCaptureState: jest.fn(),
    listAvailableInputDevices: jest.fn(),
  };

  const listeners = new Map<string, Set<(payload: unknown) => void>>();

  class MockNativeEventEmitter {
    addListener(
      eventName: string,
      cb: (payload: unknown) => void
    ): { remove: () => void } {
      const set = listeners.get(eventName) ?? new Set();
      set.add(cb);
      listeners.set(eventName, set);
      return {
        remove: () => {
          listeners.get(eventName)?.delete(cb);
        },
      };
    }
  }

  return {
    NativeEventEmitter: MockNativeEventEmitter,
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    NativeModules: { SherpaOnnx: mockNative },
    __mockNative: mockNative,
    __emitEvent: (eventName: string, payload: unknown) => {
      for (const cb of listeners.get(eventName) ?? []) cb(payload);
    },
    __listenerCount: (eventName: string) => listeners.get(eventName)?.size ?? 0,
    __resetEvents: () => listeners.clear(),
  };
});

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: jest.requireMock('react-native').__mockNative,
}));

import {
  createEmptyLiveAudioBuffer,
  releasePipelineAudioBuffer,
  resumeMicToLiveAudioBuffer,
  pauseMicToLiveAudioBuffer,
  getMicCaptureState,
} from '../index';
import { PipelineAudioErrorCode } from '../types';
import {
  listAvailableInputDevices,
  subscribeAudioInputDevicesChanged,
} from '../../audio';

describe('mic input routing events', () => {
  const liveBufferId = 'live_22222222-2222-2222-2222-222222222222';
  const rn = jest.requireMock('react-native') as any;
  const mockNative = rn.__mockNative;
  const emitEvent = rn.__emitEvent as (name: string, payload: unknown) => void;

  const refs: Array<Awaited<ReturnType<typeof createEmptyLiveAudioBuffer>>> =
    [];
  const create: typeof createEmptyLiveAudioBuffer = async (opts) => {
    const ref = await createEmptyLiveAudioBuffer(opts);
    refs.push(ref);
    return ref;
  };

  afterEach(async () => {
    while (refs.length) await releasePipelineAudioBuffer(refs.pop()!);
  });

  beforeEach(() => {
    jest.clearAllMocks();
    mockNative.createEmptyLiveAudioBuffer.mockResolvedValue({
      bufferId: liveBufferId,
      kind: 'livePcmBuffer',
      state: 'recording',
      sampleRate: 16000,
      channelCount: 1,
      numSamples: 0,
      durationUs: 0,
      totalSamplesWritten: 0,
      ringEvictedSamples: 0,
      hasActiveSpool: true,
    });
    mockNative.releasePipelineAudioBuffer.mockResolvedValue(null);
  });

  it('delivers inputChanged, interrupted and interruptionEnded to the buffer callbacks', async () => {
    const onMicInputChanged = jest.fn();
    const onMicPaused = jest.fn();
    const onMicInterruptionEnded = jest.fn();
    await create({
      onMicInputChanged,
      onMicPaused,
      onMicInterruptionEnded,
    });

    emitEvent('pipelineLiveMicEvent', {
      type: 'inputChanged',
      liveBufferId,
      reason: 'routeChange',
      input: {
        id: 'BuiltInMicrophoneInput',
        name: 'iPhone Microphone',
        kind: 'built_in_mic',
      },
    });
    emitEvent('pipelineLiveMicEvent', {
      type: 'paused',
      liveBufferId,
      reason: 'interruption',
    });
    emitEvent('pipelineLiveMicEvent', {
      type: 'interruptionEnded',
      liveBufferId,
      shouldResume: true,
    });
    // other buffer: ignored
    emitEvent('pipelineLiveMicEvent', {
      type: 'paused',
      liveBufferId: 'live_33333333-3333-3333-3333-333333333333',
      reason: 'interruption',
    });

    expect(onMicInputChanged).toHaveBeenCalledWith({
      liveBufferId,
      reason: 'routeChange',
      input: {
        id: 'BuiltInMicrophoneInput',
        name: 'iPhone Microphone',
        kind: 'built_in_mic',
      },
    });
    expect(onMicPaused).toHaveBeenCalledTimes(1);
    expect(onMicPaused).toHaveBeenCalledWith({
      liveBufferId,
      reason: 'interruption',
    });
    expect(onMicInterruptionEnded).toHaveBeenCalledWith({
      liveBufferId,
      shouldResume: true,
    });
  });

  it('reports a missing input as null and an unknown reason as routeChange', async () => {
    const onMicInputChanged = jest.fn();
    await create({ onMicInputChanged });
    emitEvent('pipelineLiveMicEvent', {
      type: 'inputChanged',
      liveBufferId,
      reason: 'x',
    });
    expect(onMicInputChanged).toHaveBeenCalledWith({
      liveBufferId,
      input: null,
      reason: 'routeChange',
    });
  });

  it('passes the error code of a lost input through onError', async () => {
    const onError = jest.fn();
    await create({ onError });
    emitEvent('pipelineLiveAudioError', {
      liveBufferId,
      code: 'AUDIO_MIC_INPUT_LOST',
      message: 'No audio input is available any more',
    });
    expect(onError).toHaveBeenCalledWith({
      liveBufferId,
      code: PipelineAudioErrorCode.MIC_INPUT_LOST,
      message: 'No audio input is available any more',
    });
  });

  it('passes the dropped-preference note of a lost input through onError', async () => {
    const onError = jest.fn();
    await create({ onError });
    const message =
      'The microphone delivered no audio and a rebuild did not help (preferred input 10 was cleared)';
    emitEvent('pipelineLiveAudioError', {
      liveBufferId,
      code: 'AUDIO_MIC_INPUT_LOST',
      message,
    });
    expect(onError.mock.calls[0][0].message).toBe(message);
  });

  it('lists the inputs the native side offers with their own names and string ids', async () => {
    mockNative.listAvailableInputDevices.mockResolvedValue([
      {
        id: 8,
        name: 'Built-in microphone (bottom)',
        kind: 'built_in_mic',
        selected: true,
        default: true,
        canSelect: true,
      },
      {
        id: '10',
        name: 'Built-in microphone (back)',
        kind: 'built_in_mic',
        selected: false,
        default: false,
        canSelect: true,
      },
    ]);
    const list = await listAvailableInputDevices();
    expect(list.map((d) => [d.id, d.name, d.default])).toEqual([
      ['8', 'Built-in microphone (bottom)', true],
      ['10', 'Built-in microphone (back)', false],
    ]);
  });

  it('leaves code absent for errors without one', async () => {
    const onError = jest.fn();
    await create({ onError });
    emitEvent('pipelineLiveAudioError', { liveBufferId, message: 'boom' });
    expect(onError.mock.calls[0][0]).not.toHaveProperty('code');
  });

  it('stops listening when the buffer is released', async () => {
    const ref = await create({
      onMicPaused: jest.fn(),
    });
    expect(rn.__listenerCount('pipelineLiveMicEvent')).toBe(1);
    await releasePipelineAudioBuffer(ref);
    refs.splice(refs.indexOf(ref), 1);
    expect(rn.__listenerCount('pipelineLiveMicEvent')).toBe(0);
  });

  it('resumes through the native module', async () => {
    mockNative.resumeMicToLiveAudioBuffer.mockResolvedValue(undefined);
    await resumeMicToLiveAudioBuffer();
    expect(mockNative.resumeMicToLiveAudioBuffer).toHaveBeenCalledTimes(1);
  });

  it('delivers paused reasons and resumed', async () => {
    const onMicPaused = jest.fn();
    const onMicResumed = jest.fn();
    await create({ onMicPaused, onMicResumed });
    for (const reason of ['user', 'input_lost', 'bogus']) {
      emitEvent('pipelineLiveMicEvent', {
        type: 'paused',
        liveBufferId,
        reason,
      });
    }
    emitEvent('pipelineLiveMicEvent', { type: 'resumed', liveBufferId });
    expect(onMicPaused.mock.calls.map((c) => c[0].reason)).toEqual([
      'user',
      'input_lost',
      'interruption',
    ]);
    expect(onMicResumed).toHaveBeenCalledWith({ liveBufferId });
  });

  it('pauses through the native module', async () => {
    mockNative.pauseMicToLiveAudioBuffer.mockResolvedValue(undefined);
    await pauseMicToLiveAudioBuffer();
    expect(mockNative.pauseMicToLiveAudioBuffer).toHaveBeenCalledTimes(1);
  });

  it('normalizes the capture state', async () => {
    mockNative.getMicCaptureState.mockResolvedValue({
      state: 'paused',
      pauseReason: 'input_lost',
      liveBufferId,
    });
    expect(await getMicCaptureState()).toEqual({
      state: 'paused',
      pauseReason: 'input_lost',
      liveBufferId,
    });
    mockNative.getMicCaptureState.mockResolvedValue({
      state: 'recording',
      pauseReason: 'user',
      liveBufferId,
    });
    expect((await getMicCaptureState()).pauseReason).toBeNull();
    mockNative.getMicCaptureState.mockResolvedValue({ state: 'x' });
    expect(await getMicCaptureState()).toEqual({
      state: 'idle',
      pauseReason: null,
      liveBufferId: null,
    });
  });

  it('names the mic error codes with the audio prefix', () => {
    expect(PipelineAudioErrorCode.MIC_INPUT_LOST).toBe('AUDIO_MIC_INPUT_LOST');
    expect(PipelineAudioErrorCode.MIC_SESSION_RESET_FAILED).toBe(
      'AUDIO_MIC_SESSION_RESET_FAILED'
    );
  });

  it('hands the fresh input list to subscribeAudioInputDevicesChanged', async () => {
    mockNative.listAvailableInputDevices.mockResolvedValue([
      {
        id: 'a',
        name: 'Built-in',
        kind: 'built_in_mic',
        selected: true,
        default: true,
        canSelect: true,
      },
      {
        id: 'b',
        name: 'Buds',
        kind: 'bluetooth',
        selected: false,
        default: false,
        canSelect: true,
      },
    ]);
    const seen = jest.fn();
    const unsubscribe = subscribeAudioInputDevicesChanged(seen);
    emitEvent('pipelineAudioInputsChanged', {});
    await new Promise((r) => setImmediate(r));
    expect(seen).toHaveBeenCalledTimes(1);
    expect(seen.mock.calls[0][0].map((d: { kind: string }) => d.kind)).toEqual([
      'built_in_mic',
      'bluetooth',
    ]);
    unsubscribe();
    expect(rn.__listenerCount('pipelineAudioInputsChanged')).toBe(0);
  });
});
