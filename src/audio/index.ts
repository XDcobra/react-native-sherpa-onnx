import { isConcreteFileSource } from '../fileio/isFileSource';
import {
  reportProgress,
  withNativeOperation,
} from '../pipeline/operationProgress';
import { NativeEventEmitter, NativeModules } from 'react-native';
import SherpaOnnx from '../NativeSherpaOnnx';
import {
  assertFileDestinationSupportedOnPlatform,
  assertFileSourceSupportedOnPlatform,
} from '../fileio/platformValidation';
import type {
  AudioOutputFormat,
  AudioSaveInput,
  AudioSaveProgressEvent,
  SaveAudioOptions,
  PipelineAudioDeviceInfo,
} from './types';
import type { FileDestination, ResolvedFileRef } from '../fileio/types';
import { resolvePipelineAudioBufferId } from '../audiobuffer';
import { normalizeAudioTimeRanges } from './ranges';
import {
  createAudioSaveProgressForwarder,
  type AudioSaveProgressForwarder,
} from './progress';

let eventEmitter: NativeEventEmitter | null = null;
function getEventEmitter(): NativeEventEmitter {
  if (!eventEmitter) {
    eventEmitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
  }
  return eventEmitter;
}

function parseResolvedFileRef(result: {
  outputKind: string;
  outputPath: string;
}): ResolvedFileRef {
  if (result.outputKind === 'contentUri') {
    return { kind: 'contentUri', uri: result.outputPath };
  }
  return { kind: 'fs', path: result.outputPath };
}

/**
 * Map quality string to internal numeric value (0=default, 1=low, 2=medium, 3=high).
 */
function mapQuality(quality?: 'low' | 'medium' | 'high'): number {
  switch (quality) {
    case 'low':
      return 1;
    case 'medium':
      return 2;
    case 'high':
      return 3;
    default:
      return 0;
  }
}

/**
 * Save audio to an encoded file at the given destination.
 *
 * Input can be:
 * - A pipeline audio buffer (offline or finalized live): ref, handle, info, or raw ID string.
 * - A FileSource for direct file-to-file encoding without intermediate buffers.
 *
 * Output: FileDestination descriptor.
 * Returns a ResolvedFileRef pointing to the written file.
 *
 * `options.onProgress` gets `encode` events while samples are written (about every 1 % or
 * 100 ms, percent at most 99) and one `finalize` event with percent 100 before the promise
 * resolves. No final event is sent when the save fails or is cancelled.
 * @throws {Error} `AUDIO_SAVE_CANCELLED` — `signal` aborted before or during the save.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — destination or source kind is not valid on this OS.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — buffer id is malformed.
 * @throws {Error} `AUDIO_SAVE_UNSUPPORTED_FORMAT` — format is not supported.
 * @throws {Error} `AUDIO_SAVE_INVALID_RANGE` — a range is NaN or inverted (`toUs` must be > `fromUs`).
 * @throws {Error} `AUDIO_SAVE_BUFFER_NOT_FOUND` — buffer is not in the native registry.
 * @throws {Error} `AUDIO_SAVE_BUFFER_NOT_FINALIZED` — live buffer is still recording.
 * @throws {Error} `AUDIO_SAVE_BUFFER_EMPTY` — buffer or selected ranges yield zero frames.
 * @throws {Error} `AUDIO_BUFFER_SOURCE_MODIFIED` — the buffer maps your spool file and it was changed in place.
 * @throws {Error} `AUDIO_TRANSFER_SPOOL_UNAVAILABLE` — finished live buffer whose spool write failed (`info.spoolFailed`).
 * @throws {Error} `AUDIO_SAVE_ENCODE_FAILED` — native encode or conversion failed.
 */
export async function saveAudioAsFile(
  input: AudioSaveInput,
  output: FileDestination,
  format: AudioOutputFormat,
  options?: SaveAudioOptions
): Promise<ResolvedFileRef> {
  assertFileDestinationSupportedOnPlatform(output);

  const outputSampleRateHz = options?.outputSampleRateHz ?? 0;
  const bitrate = options?.bitrate ?? 0;
  const quality = mapQuality(options?.quality);
  const ranges = normalizeAudioTimeRanges(options?.ranges) ?? null;

  let progress: AudioSaveProgressForwarder | null = null;

  return withNativeOperation<AudioSaveProgressEvent, ResolvedFileRef>({
    prefix: 'save',
    signal: options?.signal,
    cancelledCode: 'AUDIO_SAVE_CANCELLED',
    // Native "audioSaveProgress" events of this operation, filtered and ordered by the forwarder.
    eventName: 'audioSaveProgress',
    mapEvent: (rawEvent) => progress?.map(rawEvent) ?? null,
    onProgress: options?.onProgress,
    cancel: (operationId) => SherpaOnnx.cancelAudioSave(operationId),
    run: async (operationId) => {
      if (options?.onProgress) {
        progress = createAudioSaveProgressForwarder(
          operationId,
          options.onProgress
        );
      }

      let result: { outputKind: string; outputPath: string };

      if (isConcreteFileSource(input)) {
        assertFileSourceSupportedOnPlatform(input);
        // File-to-file path: AudioDecodeSession → AudioEncodeSession, no buffer registry
        result = await SherpaOnnx.saveFileAsAudioFile(
          input as any,
          output as any,
          format,
          outputSampleRateHz,
          bitrate,
          quality,
          operationId,
          ranges
        );
      } else {
        // Buffer path: resolve to string bufferId, look up in native registry
        result = await SherpaOnnx.saveAudioBufferToFile(
          resolvePipelineAudioBufferId(input),
          output as any,
          format,
          outputSampleRateHz,
          bitrate,
          quality,
          operationId,
          ranges
        );
      }

      // Final 100 % if the native one has not been delivered yet.
      const last = progress?.finish();
      if (last) reportProgress(options?.onProgress, last);
      return parseResolvedFileRef(result);
    },
  });
}

/**
 * Save audio as WAV 16 kHz mono 16-bit PCM.
 * Shortcut for saveAudioAsFile(input, output, 'wav', { outputSampleRateHz: 16000 }).
 *
 * Accepts both buffer references and FileSource.
 * @throws {Error} `AUDIO_SAVE_CANCELLED` — `signal` aborted before or during the save.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — destination or source kind is not valid on this OS.
 * @throws {Error} `AUDIO_INVALID_ARGUMENT` — buffer id is malformed.
 * @throws {Error} `AUDIO_SAVE_UNSUPPORTED_FORMAT` — format is not supported.
 * @throws {Error} `AUDIO_SAVE_BUFFER_NOT_FOUND` — buffer is not in the native registry.
 * @throws {Error} `AUDIO_SAVE_BUFFER_NOT_FINALIZED` — live buffer is still recording.
 * @throws {Error} `AUDIO_SAVE_ENCODE_FAILED` — native encode or conversion failed.
 */
export function saveAudioAsWav16k(
  input: AudioSaveInput,
  output: FileDestination
): Promise<ResolvedFileRef> {
  return saveAudioAsFile(input, output, 'wav', {
    outputSampleRateHz: 16000,
  });
}

export type {
  AudioOutputFormat,
  AudioSaveInput,
  AudioTimeRange,
  SaveAudioOptions,
  AudioSaveProgressEvent,
  PipelineAudioProfile,
  PipelineAudioSessionConfig,
  PipelineAudioRoutePreference,
  PipelineAudioSessionState,
  PipelineAudioDeviceInfo,
} from './types';
export { AudioSaveErrorCode } from './types';
export type { AudioSaveErrorCodeValue } from './types';
export { normalizeAudioTimeRanges } from './ranges';

// ── Pipeline Audio Session API ────────────────────────────────────────────

import type {
  PipelineAudioSessionConfig,
  PipelineAudioRoutePreference,
  PipelineAudioSessionState,
} from './types';

/**
 * Configure the pipeline audio session coordinator.
 * Call before starting mic/PCM operations to set session-level options.
 * @throws {Error} `AUDIO_SESSION_CONFIG_FAILED` — native session policy could not be applied.
 */
export async function configurePipelineAudioSession(
  config: PipelineAudioSessionConfig
): Promise<void> {
  await SherpaOnnx.configurePipelineAudioSession(config);
}

/**
 * Set the global audio route preference.
 * Applied to all active and future mic/PCM sessions.
 * On iOS this sets AVAudioSession preferred input/output; on Android it calls setPreferredDevice on all AudioRecord/AudioTrack instances.
 * @throws {Error} `AUDIO_SESSION_ROUTE_FAILED` — preferred input/output device could not be applied.
 */
export async function setPipelineAudioRoutePreference(
  preference: PipelineAudioRoutePreference
): Promise<void> {
  await SherpaOnnx.setPipelineAudioRoutePreference(
    preference.inputDeviceId ?? null,
    preference.outputDeviceId ?? null
  );
}

/**
 * Clear the global audio route preference, reverting to system defaults.
 * @throws {Error} `AUDIO_SESSION_ROUTE_FAILED` — native route preference could not be cleared.
 */
export async function clearPipelineAudioRoutePreference(): Promise<void> {
  await SherpaOnnx.clearPipelineAudioRoutePreference();
}

/**
 * Get a snapshot of the current pipeline audio session state.
 * @throws {Error} `AUDIO_SESSION_STATE_FAILED` — native session snapshot failed.
 */
export async function getPipelineAudioSessionState(): Promise<PipelineAudioSessionState> {
  const snapshot = await SherpaOnnx.getPipelineAudioSessionState();
  return snapshot as PipelineAudioSessionState;
}

/**
 * List available microphone/input devices for global route selection.
 * @throws {Error} `AUDIO_CAPTURE_FAILED` — native input-device enumeration failed.
 */
export async function listAvailableInputDevices(): Promise<
  PipelineAudioDeviceInfo[]
> {
  const raw = await SherpaOnnx.listAvailableInputDevices();
  return raw.map((device) => ({
    id: String(device.id),
    name: String(device.name),
    kind: String(device.kind),
    selected: Boolean(device.selected),
    default: Boolean(device.default),
    canSelect: Boolean(device.canSelect),
  }));
}

/**
 * Subscribe to changes of the available input devices (a device was added or removed, for
 * example Bluetooth or a wired headset). The callback gets the fresh list, so a picker can
 * update. Returns an unsubscribe function.
 */
export function subscribeAudioInputDevicesChanged(
  callback: (devices: PipelineAudioDeviceInfo[]) => void
): () => void {
  const subscription = getEventEmitter().addListener(
    'pipelineAudioInputsChanged',
    () => {
      listAvailableInputDevices()
        .then(callback)
        .catch(() => {});
    }
  );
  return () => subscription.remove();
}

/**
 * List available output/playback devices for global route selection.
 * @throws {Error} `PCM_PLAYER_FAILED` — native output-device enumeration failed.
 */
export async function listAvailableOutputDevices(): Promise<
  PipelineAudioDeviceInfo[]
> {
  const raw = await SherpaOnnx.listAvailableOutputDevices();
  return raw.map((device) => ({
    id: String(device.id),
    name: String(device.name),
    kind: String(device.kind),
    selected: Boolean(device.selected),
    default: Boolean(device.default),
    canSelect: Boolean(device.canSelect),
  }));
}

export {
  probeAudioFileDuration,
  probeAudioFileContainer,
  type AudioFileDurationProbe,
  type AudioFileContainerProbe,
} from './probe';
export {
  AudioSessionErrorCode,
  EncodeErrorCode,
  ProbeErrorCode,
} from './types';
