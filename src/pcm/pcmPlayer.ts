import { PcmPlayerErrorCode } from './types';
import {
  createInstanceIdFactory,
  createEngineLifecycle,
} from '../engine/engineLifecycle';
import { NativeEventEmitter, NativeModules } from 'react-native';
import SherpaOnnx from '../NativeSherpaOnnx';
import type {
  PcmPlayer,
  PcmPlayerOptions,
  PcmPlayerAudioBuffer,
  PcmPlayerStatus,
} from './types';
import { resolvePipelineAudioBufferId } from '../audiobuffer/index';
import { sdkError } from '../sdkError';

const nextPcmPlayerId = createInstanceIdFactory('pcm_player');

let eventEmitter: NativeEventEmitter | null = null;
function getEventEmitter(): NativeEventEmitter {
  if (!eventEmitter) {
    const nativeModule = NativeModules.SherpaOnnx as
      | {
          addListener?: (eventName: string) => void;
          removeListeners?: (count: number) => void;
        }
      | undefined;
    const supportsNativeEmitter =
      typeof nativeModule?.addListener === 'function' &&
      typeof nativeModule?.removeListeners === 'function';
    eventEmitter = new NativeEventEmitter(
      supportsNativeEmitter ? (nativeModule as any) : null
    );
  }
  return eventEmitter;
}

function invalidConfig(message: string): Error {
  return sdkError('PCM_PLAYER_INVALID_CONFIG', message);
}

/**
 * Validate `startAtUs` / `autoplay` and map them to the native arguments.
 * A missing `startAtUs` becomes `-1` ("not set"), so native keeps its default
 * start position (0 for offline buffers, the cursor default for live ones).
 */
function resolveStartOptions(options?: PcmPlayerOptions): {
  startAtUs: number;
  autoplay: boolean;
} {
  const startAtUs = options?.startAtUs;
  if (startAtUs !== undefined) {
    if (typeof startAtUs !== 'number' || !Number.isFinite(startAtUs)) {
      throw invalidConfig('startAtUs must be a finite number');
    }
    if (startAtUs < 0) {
      throw invalidConfig('startAtUs must be >= 0');
    }
  }
  const autoplay = options?.autoplay;
  if (autoplay !== undefined && typeof autoplay !== 'boolean') {
    throw invalidConfig('autoplay must be a boolean');
  }
  return { startAtUs: startAtUs ?? -1, autoplay: autoplay ?? true };
}

/**
 * Create a pipeline audio buffer player session for mono float audio playback.
 *
 * The player consumes audio frames from a pipeline buffer (offline or live)
 * and plays them via native audio backend (AudioTrack on Android, AVAudioEngine on iOS).
 *
 * By default playback starts at once from the start of the buffer. Pass
 * `startAtUs` to start at a later position (nothing before it is heard) and
 * `autoplay: false` to create the player paused there; `resume()` starts it.
 *
 * @param audioBuffer - Live or offline audio buffer to play from
 * @param options - Player configuration (volume, startAtUs, autoplay, onEnded, onPosition)
 * @returns Promise resolving to a PcmPlayer handle
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — audio buffer id is malformed.
 * @throws {Error} `PCM_PLAYER_BUFFER_NOT_FOUND` — buffer is not in the native registry, or the id is empty.
 * @throws {Error} `PCM_PLAYER_BUFFER_KIND_MISMATCH` — the id names a buffer of another kind.
 * @throws {Error} `PCM_PLAYER_CHANNEL_COUNT_MISMATCH` — the buffer is not mono.
 * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live buffer was moved into an offline buffer.
 * @throws {Error} `PCM_PLAYER_INVALID_CONFIG` — player config or backend setup is invalid
 *   (also: `startAtUs` is negative or not finite, `autoplay` is not a boolean).
 * @throws {Error} `PCM_PLAYER_FAILED` — native player create failed.
 */
export async function createPcmPlayer(
  audioBuffer: PcmPlayerAudioBuffer,
  options?: PcmPlayerOptions
): Promise<PcmPlayer> {
  const playerId = nextPcmPlayerId();
  const bufferId = resolvePipelineAudioBufferId(audioBuffer);
  const volume = options?.volume ?? 1.0;
  const { startAtUs, autoplay } = resolveStartOptions(options);

  // Subscribe before create to avoid missing the first events.
  let endedSubscription: ReturnType<NativeEventEmitter['addListener']> | null =
    null;
  let positionSubscription: ReturnType<
    NativeEventEmitter['addListener']
  > | null = null;

  if (options?.onEnded) {
    const onEnded = options.onEnded;
    endedSubscription = getEventEmitter().addListener('pcmPlayerEnded', ((
      rawEvent: unknown
    ) => {
      const event = rawEvent as { playerId: string; bufferId: string };
      if (event.playerId === playerId) {
        onEnded({ playerId: event.playerId, bufferId: event.bufferId });
      }
    }) as any);
  }

  if (options?.onPosition) {
    const onPosition = options.onPosition;
    positionSubscription = getEventEmitter().addListener('pcmPlayerPosition', ((
      rawEvent: unknown
    ) => {
      const event = rawEvent as {
        playerId: string;
        bufferId: string;
        positionUs: number;
      };
      if (event.playerId === playerId) {
        onPosition({
          playerId: event.playerId,
          bufferId: event.bufferId,
          positionUs: event.positionUs,
        });
      }
    }) as any);
  }

  try {
    await SherpaOnnx.createPcmPlayer(
      playerId,
      bufferId,
      volume,
      startAtUs,
      autoplay
    );
  } catch (e) {
    endedSubscription?.remove();
    positionSubscription?.remove();
    throw e;
  }

  const lifecycle = createEngineLifecycle({
    destroyedCode: PcmPlayerErrorCode.DESTROYED,
    instanceId: playerId,
    label: 'PcmPlayer',
  });
  const guard = lifecycle.guard;

  return {
    get playerId() {
      return playerId;
    },

    async pause(): Promise<void> {
      guard();
      return SherpaOnnx.pausePcmPlayer(playerId);
    },

    async resume(): Promise<void> {
      guard();
      return SherpaOnnx.resumePcmPlayer(playerId);
    },

    async seekTo(positionUs: number): Promise<void> {
      guard();
      if (typeof positionUs !== 'number' || !Number.isFinite(positionUs)) {
        throw invalidConfig('positionUs must be a finite number');
      }
      return SherpaOnnx.seekPcmPlayer(playerId, positionUs);
    },

    async restart(): Promise<void> {
      guard();
      return SherpaOnnx.restartPcmPlayer(playerId);
    },

    async getStatus(): Promise<PcmPlayerStatus> {
      guard();
      const raw = await SherpaOnnx.getPcmPlayerStatus(playerId);
      const state = raw.state;
      return {
        playerId: String(raw.playerId ?? playerId),
        bufferId: String(raw.bufferId ?? bufferId),
        state: state === 'playing' || state === 'ended' ? state : 'paused',
        positionUs: Number(raw.positionUs ?? 0),
      };
    },

    destroy(): Promise<void> {
      return lifecycle.destroyOnce(async () => {
        endedSubscription?.remove();
        endedSubscription = null;
        positionSubscription?.remove();
        positionSubscription = null;
        await SherpaOnnx.destroyPcmPlayer(playerId);
      });
    },
  };
}
