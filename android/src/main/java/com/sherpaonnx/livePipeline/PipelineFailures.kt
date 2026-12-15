package com.sherpaonnx.livePipeline

import com.sherpaonnx.audio.pipeline.PipelineAudioException
import com.sherpaonnx.audio.pipeline.PipelineErrorBuffer
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.ProviderErrors
import com.sherpaonnx.segment.pipeline.SegmentPipelineException
import com.sherpaonnx.text.pipeline.TextPipelineException
import java.util.concurrent.CompletableFuture

/** Both commands carry the future that must be settled even if the worker stops. */
internal sealed class PipelineCommand(val completion: CompletableFuture<Unit>) {
  class Flush(completion: CompletableFuture<Unit>) : PipelineCommand(completion)
  class Reset(completion: CompletableFuture<Unit>) : PipelineCommand(completion)
}

/**
 * Maps a throwable from a pipeline worker to the module error code stored on the pipeline.
 *
 * Out of memory (a native `std::bad_alloc` as [NativeOutOfMemoryException] or as allocation-failure text from
 * a native wrapper, a Java [OutOfMemoryError], or a coded failure with the module's `*_OUT_OF_MEMORY` code) becomes a fatal
 * failure with the module's out-of-memory code, on every execution provider. A run that failed under a provider
 * other than cpu becomes a fatal `<MODULE>_PROVIDER_FAILED`: a segment-based pipeline stops at once and completes
 * with that code (later segments would fail on the same provider), so the app can re-create the engine on cpu.
 * A coded native failure ([NativeCodedException]) keeps its code, as iOS keeps a `SoCodedError`'s
 * code (for example `LANGUAGE_ID_INSTANCE_NOT_FOUND`, `TTS_BUFFER_NOT_FOUND`,
 * `AUDIO_BUFFER_SOURCE_MODIFIED`); one that names a buffer is fatal.
 * Any other exception becomes a non-fatal failure with the module's run code; any other [Error] is fatal.
 */
internal object PipelineFailures {
  private const val MAX_CAUSE_DEPTH = 8

  fun outOfMemory(code: String, cause: Throwable, feature: String): PipelineFailureException =
    PipelineFailureException(
      code, cause.message?.takeIf { it.isNotBlank() } ?: "Not enough memory for $feature",
      fatal = true, cause = cause,
    )

  inline fun completeFlush(
    future: CompletableFuture<Unit>,
    outOfMemoryCode: String,
    feature: String,
    stopOnFailure: Boolean = false,
    flush: () -> Unit,
  ) = completeCommand(future, outOfMemoryCode, feature, stopOnFailure, flush)

  inline fun completeReset(
    future: CompletableFuture<Unit>,
    outOfMemoryCode: String,
    feature: String,
    stopOnFailure: Boolean = false,
    reset: () -> Unit,
  ) = completeCommand(future, outOfMemoryCode, feature, stopOnFailure, reset)

  // A dequeued command is no longer visible to cleanup. Reject its future before
  // propagating a fatal allocation failure to the worker's status and completion.
  private inline fun completeCommand(
    future: CompletableFuture<Unit>,
    outOfMemoryCode: String,
    feature: String,
    stopOnFailure: Boolean,
    run: () -> Unit,
  ) {
    try {
      run()
      future.complete(Unit)
    } catch (e: NativeOutOfMemoryException) {
      future.completeExceptionally(outOfMemory(outOfMemoryCode, e, feature))
      throw e
    } catch (e: OutOfMemoryError) {
      future.completeExceptionally(outOfMemory(outOfMemoryCode, e, feature))
      throw e
    } catch (e: Throwable) {
      if (isOutOfMemory(e, outOfMemoryCode)) {
        future.completeExceptionally(outOfMemory(outOfMemoryCode, e, feature))
        throw e
      }
      future.completeExceptionally(e)
      if (stopOnFailure || e is Error) throw e
    }
  }

  // A queued flush or reset may race the worker's last result.
  fun finishFlush(
    future: CompletableFuture<Unit>,
    outOfMemoryCode: String,
    code: String?,
    message: String?,
    stopped: Boolean = false,
  ) {
    if (code == outOfMemoryCode) {
      future.completeExceptionally(PipelineFailureException(code, message ?: "Out of memory", fatal = true))
    } else if (stopped) {
      future.completeExceptionally(IllegalStateException("Pipeline stopped before command could complete"))
    } else {
      future.complete(Unit)
    }
  }

  /**
   * True for a failed append or commit into a live text or segment output buffer. Only such a
   * failure on a finalized output ends a pipeline normally (reason `outputFinalized`); any other
   * exception (out of memory, an engine failure) keeps its own reason, whatever the output state.
   */
  fun isOutputWriteFailure(e: Throwable): Boolean =
    e is TextPipelineException || e is SegmentPipelineException

  fun isOutOfMemory(e: Throwable, outOfMemoryCode: String): Boolean {
    var t: Throwable? = e
    var depth = 0
    while (t != null && depth < MAX_CAUSE_DEPTH) {
      if (t is OutOfMemoryError || t is NativeOutOfMemoryException) return true
      if (t is NativeCodedException && t.code == outOfMemoryCode) return true
      if (t is PipelineFailureException && t.code == outOfMemoryCode) return true
      val message = t.message
      // Native wrappers report a failed allocation as text: "<operation> failed: std::bad_alloc".
      if (message != null && NativeFailures.isAllocationFailureText(message)) return true
      t = t.cause
      depth++
    }
    return false
  }

  /** The failure of a coded native exception: its code, message and the buffer it names. */
  fun coded(e: NativeCodedException, fatal: Boolean = e.bufferRole != null): PipelineFailureException {
    val role = e.bufferRole
    return PipelineFailureException(
      code = e.code,
      message = e.message ?: e.code,
      fatal = fatal,
      cause = e,
      errorBuffer = if (role != null) PipelineErrorBuffer(e.bufferId.orEmpty(), role, e.bufferKind.orEmpty()) else null,
    )
  }

  fun classify(
    e: Throwable,
    outOfMemoryCode: String,
    failureCode: String,
    feature: String,
    outOfMemory: Boolean = isOutOfMemory(e, outOfMemoryCode),
  ): PipelineFailureException {
    if (e is PipelineFailureException) return e
    // A provider failure keeps its own handling below (fatal, provider in the text).
    if (e is NativeCodedException && !outOfMemory && ProviderErrors.providerFailureOf(e) == null) {
      return coded(e)
    }
    // A coded audio buffer failure (for example AUDIO_CURSOR_LAG_EXCEEDED) keeps its code too.
    if (e is PipelineAudioException && !outOfMemory) {
      return PipelineFailureException(code = e.code, message = e.message ?: e.code, cause = e)
    }
    if (!outOfMemory) {
      // A run that failed under a provider other than cpu: `<MODULE>_PROVIDER_FAILED`, fatal, and
      // the completion sends the code and the provider as fields (`errorCode`, `errorProvider`).
      ProviderErrors.providerFailureOf(e)?.let { provider ->
        return PipelineFailureException(
          code = provider.code,
          message = ProviderErrors.completionError(e, provider.code),
          fatal = true,
          cause = e,
        )
      }
    }
    val detail = e.message?.takeIf { it.isNotBlank() }
    return if (outOfMemory) {
      outOfMemory(outOfMemoryCode, e, feature)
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
