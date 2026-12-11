package com.sherpaonnx.livePipeline

import com.sherpaonnx.errors.NativeCodedException

/** One live output of a pipeline: its [LiveBufKind] (live audio, text or segment) and id. */
internal class LiveOutput(val kind: Int, val bufferId: String)

/**
 * What a refused write into a pipeline's live outputs means (shared C++ `LiveOutputState.h`, the
 * same rule as iOS `SoOutputState.h`):
 * - [Gone]: an output went away (released, or a moved audio buffer): the pipeline fails with the
 *   module's code (`<MODULE>_BUFFER_NOT_FOUND`, a moved audio buffer `AUDIO_BUFFER_INVALIDATED`)
 *   and the buffer in the completion's userInfo (role `output`);
 * - [Finalized]: an output is finalized: the pipeline ends normally (reason `outputFinalized`);
 * - [None]: not a refused output write, or one into an output that still records: a failure of
 *   its own.
 */
internal sealed class OutputRefusal {
  object None : OutputRefusal()
  object Finalized : OutputRefusal()
  class Gone(val failure: PipelineFailureException) : OutputRefusal()
}

/**
 * The live outputs of one pipeline with its module's code table ([codesId], a
 * [com.sherpaonnx.errors.StartCodesId]). Built once at start; [look] costs one JNI call per
 * output and runs only after a refused write.
 */
internal class LiveOutputs(
  private val codesId: Int,
  outputs: List<LiveOutput>,
  private val native: (codesId: Int, kind: Int, bufferId: String) -> Boolean =
    { c, k, id -> LiveStartNative.nativeOutputLook(c, k, id) },
) {
  private val outputs: List<LiveOutput> = outputs.filter { it.bufferId.isNotEmpty() }

  /** After a refused write: the first output that went away wins over a finalized one. */
  fun look(): OutputRefusal {
    var finalized = false
    for (output in outputs) {
      try {
        if (native(codesId, output.kind, output.bufferId)) finalized = true
      } catch (e: NativeCodedException) {
        // Only a failure that names the output is "gone"; another one leaves the refusal as it is.
        if (e.bufferRole != null) return OutputRefusal.Gone(PipelineFailures.coded(e, fatal = true))
      }
    }
    return if (finalized) OutputRefusal.Finalized else OutputRefusal.None
  }

  /** For a caught worker exception: only a refused output write looks at the outputs. */
  fun refusal(e: Throwable): OutputRefusal =
    if (PipelineFailures.isOutputWriteFailure(e)) look() else OutputRefusal.None
}
