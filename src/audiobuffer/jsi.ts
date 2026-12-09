import { TurboModuleRegistry } from 'react-native';
import type { Spec } from '../NativeSherpaOnnx';
import { sdkError } from '../sdkError';

type SherpaOnnxJSI = {
  getOfflineBufferSamples(
    bufferId: string,
    startFrame: number,
    frameCount: number
  ): ArrayBuffer;
  /**
   * Copies whole frames (`channelCount` interleaved floats each) into `dest`
   * at `byteOffset`; `destFloats` is the room there in floats. Returns the
   * frames copied.
   */
  copyOfflineBufferSamplesInto(
    bufferId: string,
    startFrame: number,
    dest: ArrayBuffer,
    byteOffset: number,
    destFloats: number
  ): number;
  /** `targetRate` > 0 and different from `sampleRate`: resampled natively. */
  createOfflineFromSamples(
    samples: ArrayBuffer,
    sampleRate: number,
    channelCount: number,
    targetRate?: number
  ): string;
  getLiveBufferSamples(
    bufferId: string,
    startFrame: number,
    frameCount: number
  ): ArrayBuffer;
  appendSamplesToLive(
    liveBufferId: string,
    samples: ArrayBuffer,
    sampleRate: number
  ): void;
  takeVisualizationFrames(transferId: string): ArrayBuffer;
  /**
   * Audio peaks: copies `bucketCount` buckets (`channels * 2` floats
   * each) of a native peaks result into `dest`; `mergeBuckets` > 1 merges
   * neighbours. Returns the buckets written.
   */
  copyAudioPeaksInto(
    peaksId: string,
    fromBucket: number,
    dest: ArrayBuffer,
    byteOffset: number,
    bucketCount: number,
    mergeBuckets: number
  ): number;
};

declare global {
  var __SherpaOnnxJSI: SherpaOnnxJSI | undefined;
}

const getNative = (): Spec =>
  TurboModuleRegistry.getEnforcing<Spec>('SherpaOnnx');

let attemptedInstall = false;

export function isJsiAvailable(): boolean {
  return globalThis.__SherpaOnnxJSI != null;
}

export function installJsi(): boolean {
  if (isJsiAvailable()) {
    return true;
  }

  if (attemptedInstall) {
    return isJsiAvailable();
  }

  attemptedInstall = true;
  try {
    return getNative().installJsi() === true && isJsiAvailable();
  } catch {
    return false;
  }
}

export function requireJsi(): SherpaOnnxJSI {
  const jsi = globalThis.__SherpaOnnxJSI;
  if (jsi) {
    return jsi;
  }

  if (installJsi() && globalThis.__SherpaOnnxJSI) {
    return globalThis.__SherpaOnnxJSI;
  }

  throw sdkError(
    'AUDIO_JSI_NOT_INSTALLED',
    'SherpaOnnx JSI bindings are not available. Ensure react-native >= 0.73 and module initialization completed.'
  );
}
