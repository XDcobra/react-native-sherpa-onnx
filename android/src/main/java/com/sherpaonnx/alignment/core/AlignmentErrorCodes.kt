package com.sherpaonnx.alignment.core

/**
 * The alignment codes the Kotlin bridge rejects with itself (buffers, run failures). The init and
 * instance codes of the native side (invalid argument, init failed, out of memory, provider
 * failed, instance busy, instance not found) come from the shared C++ code row
 * (alignment/sherpa-onnx-alignment-init.h `kAlignmentCodes`). Bridge-only codes: the init and instance codes come from that C++ row.
 */
object AlignmentErrorCodes {
  const val TAG = "SherpaOnnxAlignment"

  const val ERR_ALIGNMENT = "ALIGNMENT_FAILED"
  const val ERR_BUFFER_NOT_FOUND = "ALIGNMENT_BUFFER_NOT_FOUND"
  const val ERR_BUFFER_KIND_MISMATCH = "ALIGNMENT_BUFFER_KIND_MISMATCH"
  const val ERR_BUFFER_EMPTY = "ALIGNMENT_BUFFER_EMPTY"
  const val ERR_INIT_FAILED = "ALIGNMENT_INIT_FAILED"
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  const val ERR_DESTROY_FAILED = "ALIGNMENT_DESTROY_FAILED"
  const val ERR_NATIVE_ACCURATE_FAILED = "ALIGNMENT_NATIVE_ACCURATE_FAILED"
  const val ERR_FORCED_CTC_FAILED = "ALIGNMENT_FORCED_CTC_FAILED"
  const val ERR_ANCHOR_OUT_OF_RANGE = "ALIGNMENT_ANCHOR_OUT_OF_RANGE"
  const val ERR_NATIVE_UNKNOWN = "ALIGNMENT_NATIVE_UNKNOWN"
  const val ALIGNMENT_OUT_OF_MEMORY = "ALIGNMENT_OUT_OF_MEMORY"
}
