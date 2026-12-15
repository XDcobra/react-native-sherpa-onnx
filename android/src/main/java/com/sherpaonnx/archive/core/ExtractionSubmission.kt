package com.sherpaonnx.archive.core

import java.util.concurrent.Executor

/**
 * The hand-over of a registered extraction to its worker thread.
 *
 * Every extraction registers its operation id (`nativeBeginOperation`) before it is queued, so a
 * cancel that arrives while it waits for a worker is honoured. That registration has exactly one
 * owner at a time:
 *
 * - until native extraction code starts, this layer owns it and ends it on every path that does not
 *   reach native code (the executor rejects the task, here; the worker fails to open its source,
 *   in the helper's `started` flag);
 * - from the moment native code starts, the native extraction ends it itself (ArchiveHelper::Extract
 *   `FinishOperation`), so this layer must not end it again.
 */
internal object ExtractionSubmission {
  /**
   * Queues [task] on [executor]. When the executor rejects it (shut down, saturated), the
   * registration is ended through [endOperation] and [onRejected] answers the promise; the task
   * then never runs. @return true when the task was queued.
   */
  fun submit(
    executor: Executor,
    operationId: String,
    endOperation: (String) -> Unit,
    onRejected: (Throwable) -> Unit,
    task: () -> Unit,
  ): Boolean =
    try {
      executor.execute(task)
      true
    } catch (e: Throwable) {
      endOperation(operationId)
      onRejected(e)
      false
    }
}
