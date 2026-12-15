package com.sherpaonnx.separation.core

/**
 * The separation codes the Kotlin bridge rejects with itself (buffers, pipelines, run failures).
 * The init and instance codes of the native side (invalid option, init failed, out of memory,
 * provider failed, instance busy, instance not found) come from the shared C++ code row
 * (separation/sherpa-onnx-separation-init.h `kSeparationCodes`). Bridge-only codes: the init and instance codes come from that C++ row.
 */
object SeparationErrorCodes {
  const val TAG = "SherpaOnnxSeparation"

  const val SEPARATION_DETECT_FAILED = "SEPARATION_DETECT_FAILED"

  /** An init that returned no result (the native code row names every other init failure). */
  const val SEPARATION_INIT_FAILED = "SEPARATION_INIT_FAILED"
  const val SEPARATION_FAILED = "SEPARATION_FAILED"
  const val SEPARATION_BUFFER_KIND_MISMATCH = "SEPARATION_BUFFER_KIND_MISMATCH"
  const val SEPARATION_BUFFER_NOT_FOUND = "SEPARATION_BUFFER_NOT_FOUND"
  const val SEPARATION_OUTPUT_NOT_EMPTY = "SEPARATION_OUTPUT_NOT_EMPTY"
  const val SEPARATION_STEM_COUNT_MISMATCH = "SEPARATION_STEM_COUNT_MISMATCH"
  const val SEPARATION_OUT_OF_MEMORY = "SEPARATION_OUT_OF_MEMORY"
  /** A stem count, buffer or live argument the call rejects (the instance and option codes come from native). */
  const val SEPARATION_INVALID_ARGUMENT = "SEPARATION_INVALID_ARGUMENT"
  /**
   * The native code of a use of an instance without a usable engine (the shared C++ code row).
   * A live worker that gets it from a native call ends quietly: its engine was destroyed or
   * re-initialized under it, and the pipeline is being stopped.
   */
  const val SEPARATION_INSTANCE_NOT_FOUND = "SEPARATION_INSTANCE_NOT_FOUND"
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  const val SEPARATION_DESTROY_FAILED = "SEPARATION_DESTROY_FAILED"
}
