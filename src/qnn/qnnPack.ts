import { isQnnHtpArch, type QnnDeviceInfo, type QnnHtpArch } from './qnnDevice';

/**
 * What the files of a QNN context-binary pack say about it (`qnn` of a detect result). Every field
 * is read from the files, never from the pack's name; a field the files do not state is absent.
 */
export type QnnPackInfo = {
  /** The context binaries, in file-role order (`model.bin`; else encoder, predictor, decoder, ...). */
  contextBinaries: string[];
  /**
   * Target SoC (e.g. `'SM8650'`), from the QNN System API (`QnnSystemContext_getBinaryInfo`) of the
   * `libQnnSystem.so` your app ships. Absent when the runtime is not there or does not say
   * (see `binaryInfo`); nothing is read from the file's bytes or guessed from names.
   */
  socModel?: string;
  /** The raw `Qnn_SocModel_t` id the System API reported (also set when the id has no name in the SDK's table). */
  socModelId?: number;
  /** HTP architecture of `socModel`, from the SDK's one native SoC table. */
  htpArch?: QnnHtpArch;
  /**
   * `'ok'`, or why there is no SoC: `'platform'` (iOS), `'library_missing'` (no `libQnnSystem.so`), `'symbol_missing'`,
   * `'no_provider'`, `'unreadable_file'`, `'info_failed'`, `'soc_not_in_binary_info'` (an old binary
   * info version), `'mixed_soc'` (the binaries disagree).
   */
  binaryInfo: string;
  /** One line of detail when `binaryInfo` is not `'ok'` (the loader's message or the QNN error code). */
  binaryInfoDetail?: string;
  /** Input window in seconds, from the pack's `info.txt` (`num_seconds`). */
  inputWindowSec?: number;
  /** Input window in feature frames, from the pack's `info.txt` (`num_frames`). */
  inputFrames?: number;
  /**
   * The pack is a streaming model: its `info.txt` states a chunk size (`chunk_size`,
   * `chunk_size_ms`) instead of an input window. Create it with `createStreamingStt`.
   */
  streaming?: boolean;
  /** The chunk size in milliseconds, when `info.txt` states it so. */
  chunkMs?: number;
};

/** Reads the native `qnn` map of a detect result; `undefined` when it holds no context binary. */
export function readQnnPackInfo(raw: unknown): QnnPackInfo | undefined {
  if (raw == null || typeof raw !== 'object') return undefined;
  const map = raw as Record<string, unknown>;
  const joined =
    typeof map.contextBinaries === 'string' ? map.contextBinaries : '';
  const contextBinaries = joined.split(',').filter((p) => p.length > 0);
  if (contextBinaries.length === 0) return undefined;
  const out: QnnPackInfo = {
    contextBinaries,
    binaryInfo:
      typeof map.binaryInfo === 'string' && map.binaryInfo
        ? map.binaryInfo
        : 'library_missing',
  };
  if (typeof map.binaryInfoDetail === 'string' && map.binaryInfoDetail) {
    out.binaryInfoDetail = map.binaryInfoDetail;
  }
  const id = Number(map.socModelId);
  if (typeof map.socModelId === 'string' && Number.isInteger(id) && id > 0) {
    out.socModelId = id;
  }
  if (typeof map.socModel === 'string' && map.socModel) {
    out.socModel = map.socModel;
    if (isQnnHtpArch(map.htpArch)) out.htpArch = map.htpArch;
  }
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
  if (map.streaming === 'true') out.streaming = true;
  const chunkMs = Number(map.chunkMs);
  if (
    typeof map.chunkMs === 'string' &&
    Number.isInteger(chunkMs) &&
    chunkMs > 0
  ) {
    out.chunkMs = chunkMs;
  }
  return out;
}

/**
 * Whether a pack targets this device: `true` when the SoC the pack's files name equals the
 * device's SoC, `false` when they differ or the device cannot run QNN at all (not a Qualcomm
 * phone, an unsupported SoC, iOS), `null` when it cannot be told: the pack's files state no SoC,
 * or the device's SoC cannot be read (`soc_unknown`). It reads the files and the device only.
 */
export function qnnPackMatchesDevice(
  pack: Pick<QnnPackInfo, 'socModel'>,
  device: Pick<QnnDeviceInfo, 'eligible' | 'soc' | 'reason'>
): boolean | null {
  if (!pack.socModel) return null;
  if (device.reason === 'soc_unknown') return null;
  if (!device.eligible || !device.soc) return false;
  return pack.socModel === device.soc;
}
