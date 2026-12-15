import type { QnnDeviceInfo } from '../qnn/qnnDevice';
import type { ModelMeta } from './types';

/** Target and window stated by a QNN release name, before inspecting the files. */
export type QnnRelease = {
  soc: string;
  windowSec?: number;
  streaming: boolean;
  /** Name with the QNN prefix, window token and archive extension removed. */
  stem: string;
};

export function parseQnnReleaseName(name: string): QnnRelease | undefined {
  const match = /^sherpa-onnx-qnn-([a-z0-9_ -]+)-binary-([a-z0-9._-]+)$/i.exec(
    name.replace(/\.tar\.bz2$/i, '')
  );
  if (!match) return undefined;

  // Match NormalizeQnnSocModel, which supplies getQnnDeviceInfo().soc.
  const soc = /^((?:SM|SA|QCS)\d{4})(?:[-_ ]?[A-Z0-9]{1,3})?$/i
    .exec(match[1]!.trim())?.[1]
    ?.toUpperCase();
  if (!soc) return undefined;

  const body = match[2]!;
  const leading = /^(\d+)-seconds-(?=.)/i.exec(body);
  const embedded = /-(\d+)s(?=-|$)/i.exec(body);
  const window = leading ?? embedded;
  const windowSec = window ? Number(window[1]) : undefined;
  if (
    windowSec !== undefined &&
    (!Number.isSafeInteger(windowSec) || windowSec <= 0)
  ) {
    return undefined;
  }
  const stem = window
    ? body.slice(0, window.index) + body.slice(window.index + window[0].length)
    : body;
  return {
    soc,
    ...(windowSec === undefined ? {} : { windowSec }),
    streaming: /(?:^|-)streaming(?:-|$)/i.test(stem),
    stem,
  };
}

/** Whether the release name targets the normalized SoC of an eligible device. */
export function qnnReleaseMatchesDevice(
  meta: Pick<ModelMeta, 'qnnRelease'>,
  info: Pick<QnnDeviceInfo, 'eligible' | 'soc' | 'reason'>
): boolean {
  return (
    info.eligible &&
    info.reason !== 'soc_unknown' &&
    !!info.soc &&
    meta.qnnRelease?.soc === info.soc
  );
}
