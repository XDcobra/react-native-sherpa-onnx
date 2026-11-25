/**
 * Offline speech segmentation and the audio pipelines read an offline buffer as one mono
 * stream: segment offsets are frames, and the segmenter counts samples as time. A
 * multi-channel buffer (a `forceMono: false` decode) is refused up front; decode with
 * `forceMono` (the default) to get a mono one.
 */
export function monoInputError(
  info: { channelCount: number },
  callerLabel: string
): string | undefined {
  if (info.channelCount === 1) return undefined;
  return `AUDIO_INVALID_ARGUMENT: ${callerLabel} needs a mono offline audio buffer (got ${info.channelCount} channels); decode with forceMono or downmix first`;
}
