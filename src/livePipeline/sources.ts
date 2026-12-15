import type {
  LiveAudioBufferIdSource,
  LiveAudioBufferRef,
} from '../audiobuffer/types';
import type {
  LiveSegmentBufferIdSource,
  LiveSegmentBufferRef,
} from '../segmentbuffer/types';
import type {
  LiveTextBufferIdSource,
  LiveTextBufferRef,
} from '../textbuffer/types';

function hasInfoKind(buffer: unknown, kind: string): boolean {
  if (typeof buffer !== 'object' || buffer === null || !('info' in buffer)) {
    return false;
  }
  const info = (buffer as { info?: unknown }).info;
  return (
    typeof info === 'object' &&
    info !== null &&
    (info as { kind?: unknown }).kind === kind
  );
}

/** True for a live PCM buffer id (`live_…`) or a live PCM buffer ref. */
export function isLiveAudioSource(
  buffer: unknown
): buffer is LiveAudioBufferIdSource {
  if (typeof buffer === 'string') return buffer.startsWith('live_');
  return hasInfoKind(buffer as LiveAudioBufferRef, 'livePcmBuffer');
}

/** True for a live text buffer id (`txt_live_…`) or a live text buffer ref. */
export function isLiveTextSource(
  buffer: unknown
): buffer is LiveTextBufferIdSource {
  if (typeof buffer === 'string') return buffer.startsWith('txt_live_');
  return hasInfoKind(buffer as LiveTextBufferRef, 'liveTextBuffer');
}

/** True for a live segment buffer id (`seg_live_…`) or a live segment buffer ref. */
export function isLiveSegmentSource(
  buffer: unknown
): buffer is LiveSegmentBufferIdSource {
  if (typeof buffer === 'string') return buffer.startsWith('seg_live_');
  return hasInfoKind(buffer as LiveSegmentBufferRef, 'liveSegmentBuffer');
}
