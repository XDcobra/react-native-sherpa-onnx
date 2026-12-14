/**
 * Generic streaming pipeline types.
 *
 * These are pipeline orchestration primitives shared by all streaming pipeline
 * types (enhancement, STT, TTS, alignment, etc.).  Field names are intentionally
 * generic ("units") because different pipelines produce/consume different data
 * types (audio samples, text characters, …).
 */

/**
 * The buffer a pipeline failure names: a live output that was released (or a live audio output
 * moved into an offline buffer) while the pipeline ran. The rejection carries it as `userInfo`.
 */
export interface StreamingPipelineErrorBuffer {
  bufferId: string;
  bufferRole: 'input' | 'output' | 'auxiliary';
  bufferKind: string;
}

export interface StreamingPipelineStatus {
  pipelineId: string;
  isRunning: boolean;
  chunksProcessed: number;
  /** Total units read from the input buffer (audio samples, text chars, …). */
  unitsRead: number;
  /** Total units written to the output buffer (audio samples, text chars, …). */
  unitsWritten: number;
  error: string | null;
  /** Module error code of `error` when the failure has one, for example `STT_OUT_OF_MEMORY`. */
  errorCode?: string | null;
  /** The execution provider of a `<MODULE>_PROVIDER_FAILED` failure (native field), when it is one. */
  errorProvider?: string | null;
  /** The buffer `error` names (an output that went away), when it names one. */
  errorBuffer?: StreamingPipelineErrorBuffer | null;
}

/**
 * Why a pipeline ended:
 * - `completed`: the input ended and everything was processed.
 * - `outputFinalized`: an output buffer was finalized while the pipeline ran, so it stopped writing
 *   and ended normally (not a failure; the remaining input is not processed).
 * - `stopped`: `stop()` was called.
 * - `error`: it failed (the promise rejects).
 */
export type StreamingPipelineCompletionReason =
  | 'completed'
  | 'outputFinalized'
  | 'stopped'
  | 'error';

export interface StreamingPipelineCompletion {
  pipelineId: string;
  reason: StreamingPipelineCompletionReason;
  chunksProcessed: number;
  /** Total units read from the input buffer (audio samples, text chars, …). */
  unitsRead: number;
  /** Total units written to the output buffer (audio samples, text chars, …). */
  unitsWritten: number;
  error: string | null;
  /** Module error code of `error` when the failure has one, for example `STT_OUT_OF_MEMORY`. */
  errorCode?: string | null;
  /** The execution provider of a `<MODULE>_PROVIDER_FAILED` failure (native field), when it is one. */
  errorProvider?: string | null;
  /** The buffer `error` names (an output that went away), when it names one. */
  errorBuffer?: StreamingPipelineErrorBuffer | null;
}

export interface StreamingPipelineHandle {
  readonly pipelineId: string;
  /**
   * Settles exactly once when the native pipeline reaches a terminal state.
   *
   * - Resolves with `reason: 'completed'` when normal drain/flush finished.
   * - Resolves with `reason: 'outputFinalized'` when an output buffer was finalized while the
   *   pipeline ran: it stops writing and ends normally.
   * - Resolves with `reason: 'stopped'` when explicitly stopped. A failure recorded before the stop
   *   request still rejects with its error code; a failure caused by the stop itself or occurring after
   *   the request is reported as `'stopped'`.
   * - Rejects when `reason: 'error'`. The thrown error's `code` is the module code of the failure
   *   (for example `STT_OUT_OF_MEMORY`, `KWS_INTERNAL_ERROR`); `PIPELINE_FAILED` only when native sends
   *   no code. The error details are attached as `completion`.
   * - Rejects with `AUDIO_BUFFER_INVALIDATED` (live audio input released while it still records),
   *   `TEXT_BUFFER_NOT_FOUND` (live text input released) or `SEGMENT_BUFFER_NOT_FOUND` (the segment
   *   buffer an overload reads, released) when an input goes away while the pipeline runs: it never
   *   waits for a gone input. A finalized live audio input is read to its end first.
   * - Rejects with the module's `<MODULE>_BUFFER_NOT_FOUND` (for example `STT_BUFFER_NOT_FOUND`;
   *   a moved live audio output `AUDIO_BUFFER_INVALIDATED`) when a live output is released while
   *   the pipeline writes it; `userInfo` names it (`bufferId`, `bufferRole: 'output'`,
   *   `bufferKind`). A finalized output ends the pipeline normally (`'outputFinalized'`).
   */
  readonly completed: Promise<StreamingPipelineCompletion>;
  stop(): Promise<void>;
  flush(): Promise<void>;
  reset(): Promise<void>;
  getStatus(): Promise<StreamingPipelineStatus>;
}
