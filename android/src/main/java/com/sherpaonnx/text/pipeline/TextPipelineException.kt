package com.sherpaonnx.text.pipeline

/**
 * Typed runtime failure for text pipeline operations that need a stable error code.
 */
class TextPipelineException(
  val code: String,
  override val message: String,
  cause: Throwable? = null
) : RuntimeException(message, cause)

/**
 * Runs a native text buffer call: its coded failure (`NativeCodedException`, the native
 * TEXT_* code) becomes a [TextPipelineException] with that code, so callers and pipeline workers
 * see one exception type for text buffer failures.
 */
internal inline fun <T> textNative(block: () -> T): T =
  try {
    block()
  } catch (e: com.sherpaonnx.errors.NativeCodedException) {
    throw TextPipelineException(e.code, e.message ?: e.code, e)
  }
