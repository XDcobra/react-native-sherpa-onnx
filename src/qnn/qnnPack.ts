import type { QnnDeviceInfo } from './qnnDevice';

/**
 * What the files of a QNN context-binary pack say about it (`qnn` of a detect result). Every field
 * is read from the files, never from the pack's name; a field the files do not state is absent.
 */
export type QnnPackInfo = {
  /** The context binaries, in file-role order (`model.bin`; else encoder, predictor, decoder, ...). */
  contextBinaries: string[];
  /** Target SoC read from the context binaries' header (e.g. `'SM8650'`). */
  socModel?: string;
  /** HTP architecture of that SoC (e.g. `'V75'`). */
  htpArch?: string;
  /** Input window in seconds, from the pack's `info.txt` (`num_seconds`). */
  inputWindowSec?: number;
  /** Input window in feature frames, from the pack's `info.txt` (`num_frames`). */
  inputFrames?: number;
};

/** Reads the native `qnn` map of a detect result; `undefined` when it holds no context binary. */
export function readQnnPackInfo(raw: unknown): QnnPackInfo | undefined {
  if (raw == null || typeof raw !== 'object') return undefined;
  const map = raw as Record<string, unknown>;
  const joined =
    typeof map.contextBinaries === 'string' ? map.contextBinaries : '';
  const contextBinaries = joined.split(',').filter((p) => p.length > 0);
  if (contextBinaries.length === 0) return undefined;
  const out: QnnPackInfo = { contextBinaries };
  if (typeof map.socModel === 'string' && map.socModel)
    out.socModel = map.socModel;
  if (typeof map.htpArch === 'string' && map.htpArch) out.htpArch = map.htpArch;
  const sec = Number(map.inputWindowSec);
  if (
    typeof map.inputWindowSec === 'string' &&
    Number.isFinite(sec) &&
    sec > 0
  ) {
    out.inputWindowSec = sec;
  }
  const frames = Number(map.inputFrames);
  if (
    typeof map.inputFrames === 'string' &&
    Number.isInteger(frames) &&
    frames > 0
  ) {
    out.inputFrames = frames;
  }
  return out;
}

/**
 * Whether a pack targets this device: `true` when the SoC the pack's files name equals the
 * device's SoC, `false` when they differ, `null` when either side is unknown (the files state no
 * SoC, or the device is not an eligible Qualcomm phone). It reads the files and the device only.
 */
export function qnnPackMatchesDevice(
  pack: Pick<QnnPackInfo, 'socModel'>,
  device: Pick<QnnDeviceInfo, 'eligible' | 'soc'>
): boolean | null {
  if (!pack.socModel || !device.eligible || !device.soc) return null;
  return pack.socModel === device.soc;
}
