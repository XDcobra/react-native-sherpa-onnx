package com.sherpaonnx.livePipeline

import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException

/**
 * Maps a throwable from a pipeline worker to the module error code stored on the pipeline.
 *
 * Out of memory (a native `std::bad_alloc` as [NativeOutOfMemoryException] or as allocation-failure text from
 * a native wrapper, a Java [OutOfMemoryError], or a module `*_OUT_OF_MEMORY` code in the message) becomes a fatal
 * failure with the module's out-of-memory code. Any other exception becomes a non-fatal
 * failure with the module's run code; any other [Error] is fatal.
 */
internal object PipelineFailures {
  private const val MAX_CAUSE_DEPTH = 8

  fun isOutOfMemory(e: Throwable, outOfMemoryCode: String): Boolean {
    var t: Throwable? = e
    var depth = 0
    while (t != null && depth < MAX_CAUSE_DEPTH) {
      if (t is OutOfMemoryError || t is NativeOutOfMemoryException) return true
      val message = t.message
      // Native wrappers report a failed allocation as text: "<operation> failed: std::bad_alloc".
      if (message != null && (message.startsWith(outOfMemoryCode) || NativeFailures.isAllocationFailureText(message))) {
        return true
      }
      t = t.cause
      depth++
    }
    return false
  }

  fun classify(
    e: Throwable,
    outOfMemoryCode: String,
    failureCode: String,
    feature: String,
    outOfMemory: Boolean = isOutOfMemory(e, outOfMemoryCode),
  ): PipelineFailureException {
    if (e is PipelineFailureException) return e
    val detail = e.message?.takeIf { it.isNotBlank() }
    return if (outOfMemory) {
      PipelineFailureException(
        code = outOfMemoryCode,
        message = detail ?: "Not enough memory for $feature",
        fatal = true,
        cause = e,
      )
    } else {
      PipelineFailureException(
        code = failureCode,
        message = detail ?: "Failed to run $feature",
        fatal = e is Error,
        cause = e,
      )
    }
  }
}
