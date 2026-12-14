import { detectModel } from 'react-native-sherpa-onnx/detect';
import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import {
  prepareQnnRuntime,
  type ProviderRequest,
} from 'react-native-sherpa-onnx/provider';

/**
 * Example policy for QNN packs: a model whose files are QNN context binaries runs only with the
 * provider `qnn` (any other provider ends `model_mismatch`), so the screens pass `['qnn']` for
 * one and prepare the QNN runtime first (a no-op off an eligible Snapdragon). The SDK decides
 * from the files (`detectModel(...).qnn`), never from the folder name.
 */
async function prepared(): Promise<ProviderRequest> {
  await prepareQnnRuntime().catch(() => undefined);
  return ['qnn'];
}

/** `['qnn']` for a QNN pack (after prepareQnnRuntime), else undefined (the default provider). */
export async function providerForSttModel(
  modelSource: FileSource
): Promise<ProviderRequest | undefined> {
  const hit = await detectModel(modelSource).catch(() => undefined);
  if (!hit || !hit.matched || !hit.qnn) return undefined;
  return prepared();
}

/** `['qnn']` for a customConfig with QNN context binaries (qnn* keys), else undefined. */
export async function providerForSttCustomConfig(
  customConfig: Readonly<Record<string, unknown>>
): Promise<ProviderRequest | undefined> {
  const qnn = Object.keys(customConfig).some((key) => key.startsWith('qnn'));
  return qnn ? prepared() : undefined;
}

/** The attempts of a failed create, one line each (`qnn unavailable/model_mismatch: ...`). */
export function attemptLines(err: unknown): string {
  const attempts = (
    err as {
      userInfo?: {
        attempts?: ReadonlyArray<{
          provider: string;
          outcome: string;
          reason?: string;
          message?: string;
        }>;
      };
    }
  )?.userInfo?.attempts;
  if (!Array.isArray(attempts) || attempts.length === 0) return '';
  return attempts
    .map(
      (a) =>
        `${a.provider} ${a.outcome}${a.reason ? `/${a.reason}` : ''}${
          a.message ? `: ${a.message}` : ''
        }`
    )
    .join('\n');
}
