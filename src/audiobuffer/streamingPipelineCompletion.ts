import { PipelineErrorCode } from '../errors/commonErrorCodes';
import { sdkError } from '../sdkError';
import { NativeEventEmitter, NativeModules } from 'react-native';
import SherpaOnnx from '../NativeSherpaOnnx';
import {
  markPipelineCompletionHandled,
  pipelineFailureError,
  rememberFinishedPipeline,
} from './streamingPipelineControl';

import type {
  StreamingPipelineCompletion,
  StreamingPipelineCompletionReason,
  StreamingPipelineErrorBuffer,
  StreamingPipelineStatus,
} from './streamingPipelineTypes';

function logStreamingPipelineCompletion(
  completion: StreamingPipelineCompletion
): void {
  if (typeof __DEV__ === 'undefined' || !__DEV__) {
    return;
  }
  console.log('[SherpaOnnx:StreamingPipeline] completed', {
    pipelineId: completion.pipelineId,
    reason: completion.reason,
    chunksProcessed: completion.chunksProcessed,
    unitsRead: completion.unitsRead,
    unitsWritten: completion.unitsWritten,
    error: completion.error,
    errorCode: completion.errorCode,
  });
}

type NativeSubscription = { remove: () => void };

type PendingCompletion = {
  promise: Promise<StreamingPipelineCompletion>;
  resolve: (value: StreamingPipelineCompletion) => void;
  reject: (reason?: unknown) => void;
  settled: boolean;
};

const pendingCompletions = new Map<string, PendingCompletion>();

let completionSubscription: NativeSubscription | null = null;

function normalizeReason(value: unknown): StreamingPipelineCompletionReason {
  if (
    value === 'stopped' ||
    value === 'error' ||
    value === 'completed' ||
    value === 'outputFinalized'
  ) {
    return value;
  }
  return 'completed';
}

function toSafeNumber(value: unknown): number {
  if (typeof value !== 'number' || !Number.isFinite(value)) {
    return 0;
  }
  return value;
}

function normalizeCompletionEvent(
  event: unknown
): StreamingPipelineCompletion | null {
  const raw = event as Record<string, unknown> | null;
  if (raw == null) {
    return null;
  }

  const pipelineId = typeof raw.pipelineId === 'string' ? raw.pipelineId : null;
  if (!pipelineId) {
    return null;
  }

  const reason = normalizeReason(raw.reason);
  const error =
    raw.error == null
      ? null
      : typeof raw.error === 'string'
      ? raw.error
      : String(raw.error);

  const errorCode =
    typeof raw.errorCode === 'string' && raw.errorCode.length > 0
      ? raw.errorCode
      : null;

  const errorProvider = normalizeErrorProvider(raw.errorProvider);
  const errorBuffer = normalizeErrorBuffer(raw.errorBuffer);
  return {
    pipelineId,
    reason,
    chunksProcessed: toSafeNumber(raw.chunksProcessed),
    unitsRead: toSafeNumber(raw.unitsRead),
    unitsWritten: toSafeNumber(raw.unitsWritten),
    error,
    errorCode,
    ...(errorProvider ? { errorProvider } : {}),
    ...(errorBuffer ? { errorBuffer } : {}),
  };
}

/** The provider a native provider failure names (`errorProvider`), else undefined. */
export function normalizeErrorProvider(value: unknown): string | undefined {
  return typeof value === 'string' && value.length > 0 ? value : undefined;
}

/** The buffer a native failure names (`{ bufferId, bufferRole, bufferKind }`), else null. */
export function normalizeErrorBuffer(
  value: unknown
): StreamingPipelineErrorBuffer | null {
  const raw = value as Record<string, unknown> | null | undefined;
  if (raw == null || typeof raw !== 'object') return null;
  const role = raw.bufferRole;
  if (role !== 'input' && role !== 'output' && role !== 'auxiliary')
    return null;
  return {
    bufferId: typeof raw.bufferId === 'string' ? raw.bufferId : '',
    bufferRole: role,
    bufferKind: typeof raw.bufferKind === 'string' ? raw.bufferKind : '',
  };
}

function statusToCompletion(
  status: StreamingPipelineStatus
): StreamingPipelineCompletion {
  return {
    pipelineId: status.pipelineId,
    reason: status.error ? 'error' : 'completed',
    chunksProcessed: status.chunksProcessed,
    unitsRead: status.unitsRead,
    unitsWritten: status.unitsWritten,
    error: status.error,
    errorCode: status.errorCode ?? null,
    ...(status.error && status.errorProvider
      ? { errorProvider: status.errorProvider }
      : {}),
    ...(status.error && status.errorBuffer
      ? { errorBuffer: normalizeErrorBuffer(status.errorBuffer) }
      : {}),
  };
}

function maybeTearDownCompletionSubscription(): void {
  if (pendingCompletions.size > 0) return;
  completionSubscription?.remove();
  completionSubscription = null;
}

function settlePendingCompletion(
  completion: StreamingPipelineCompletion
): void {
  const pending = pendingCompletions.get(completion.pipelineId);
  if (!pending || pending.settled) return;

  pending.settled = true;
  pendingCompletions.delete(completion.pipelineId);
  rememberFinishedPipeline(completion);

  if (completion.reason === 'error') {
    logStreamingPipelineCompletion(completion);
    const error = pipelineFailureError(completion);
    pending.reject(error);
  } else {
    logStreamingPipelineCompletion(completion);
    pending.resolve(completion);
  }

  maybeTearDownCompletionSubscription();
}

/**
 * The safety net of a stop whose native completion never arrived: settles the pending completion
 * of `pipelineId` from the native status of the finished (or unknown) pipeline. A pipeline that
 * ended with an error keeps it (`reason: 'error'`, like the completion would have); any other ends
 * as `'stopped'`, the reason of a stop. Returns false when nothing was pending (the completion
 * arrived meanwhile, or no completion was ever awaited for this pipeline).
 * @internal
 */
export function settlePendingCompletionAfterStop(
  pipelineId: string,
  status?: Partial<StreamingPipelineStatus> | null
): boolean {
  const pending = pendingCompletions.get(pipelineId);
  if (!pending || pending.settled) return false;
  const error =
    typeof status?.error === 'string' && status.error.length > 0
      ? status.error
      : null;
  const completion: StreamingPipelineCompletion = {
    pipelineId,
    reason: error ? 'error' : 'stopped',
    chunksProcessed: toSafeNumber(status?.chunksProcessed),
    unitsRead: toSafeNumber(status?.unitsRead),
    unitsWritten: toSafeNumber(status?.unitsWritten),
    error,
    errorCode: error ? status?.errorCode ?? null : null,
    ...(error && status?.errorProvider
      ? { errorProvider: status.errorProvider }
      : {}),
    ...(error && status?.errorBuffer
      ? { errorBuffer: normalizeErrorBuffer(status.errorBuffer) }
      : {}),
  };
  settlePendingCompletion(completion);
  return true;
}

function ensureCompletionSubscription(): void {
  if (completionSubscription) return;

  const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
  completionSubscription = emitter.addListener(
    'streamingPipelineCompleted',
    (event: unknown) => {
      const completion = normalizeCompletionEvent(event);
      if (!completion) return;
      settlePendingCompletion(completion);
    }
  );
}

function startImmediateStatusFallback(pipelineId: string): void {
  // Covers a rare race where native completion can happen before JS subscribes.
  Promise.resolve()
    .then(async () => {
      const pending = pendingCompletions.get(pipelineId);
      if (!pending || pending.settled) return;

      try {
        const status = await SherpaOnnx.getStreamingPipelineStatus(pipelineId);
        if (!status.isRunning) {
          settlePendingCompletion(statusToCompletion(status));
        }
      } catch {
        // Ignore and continue waiting for the native completion event.
      }
    })
    .catch(() => {
      // Ignore fallback errors.
    });
}

export function createStreamingPipelineCompletionPromise(
  pipelineId: string
): Promise<StreamingPipelineCompletion> {
  const trimmedPipelineId = pipelineId.trim();
  if (trimmedPipelineId.length === 0) {
    throw sdkError(
      PipelineErrorCode.NOT_FOUND,
      'pipelineId is required to create pipeline completion promise'
    );
  }

  const existing = pendingCompletions.get(trimmedPipelineId);
  if (existing) {
    return existing.promise;
  }

  ensureCompletionSubscription();

  let resolveFn: ((value: StreamingPipelineCompletion) => void) | null = null;
  let rejectFn: ((reason?: unknown) => void) | null = null;

  const promise = new Promise<StreamingPipelineCompletion>(
    (resolve, reject) => {
      resolveFn = resolve;
      rejectFn = reject;
    }
  );

  // A failed pipeline whose handle nobody awaits must not raise an unhandled rejection.
  markPipelineCompletionHandled(promise);
  pendingCompletions.set(trimmedPipelineId, {
    promise,
    resolve: resolveFn!,
    reject: rejectFn!,
    settled: false,
  });

  startImmediateStatusFallback(trimmedPipelineId);
  return promise;
}
