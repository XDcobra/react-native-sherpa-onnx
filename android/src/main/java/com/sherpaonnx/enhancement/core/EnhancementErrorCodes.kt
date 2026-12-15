package com.sherpaonnx.enhancement.core

/**
 * The enhancement codes the Kotlin bridge rejects with itself (buffers, pipelines, run failures).
 * The init and instance codes of the native side (invalid option, init failed, out of memory,
 * provider failed, instance busy, instance not found) come from the shared C++ code row
 * (enhancement/sherpa-onnx-enhancement-init.h `kEnhancementCodes`). Bridge-only codes: the init and instance codes come from that C++ row.
 */
object EnhancementErrorCodes {
  const val TAG = "SherpaOnnxEnhancement"

  const val ENHANCEMENT_DETECT_FAILED = "ENHANCEMENT_DETECT_FAILED"

  /** An init that returned no result (the native code row names every other init failure). */
  const val ENHANCEMENT_INIT_FAILED = "ENHANCEMENT_INIT_FAILED"
  const val ENHANCEMENT_FAILED = "ENHANCEMENT_FAILED"
  /** A voice sample the engine rejected (the instance and option codes come from native). */
  const val ENHANCEMENT_INVALID_ARGUMENT = "ENHANCEMENT_INVALID_ARGUMENT"
  /**
   * The native code of a use of an instance without a usable engine (the shared C++ code row).
   * A live worker that gets it from a native call ends quietly: its engine was destroyed or
   * re-initialized under it, and the pipeline is being stopped.
   */
  const val ENHANCEMENT_INSTANCE_NOT_FOUND = "ENHANCEMENT_INSTANCE_NOT_FOUND"
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  const val ENHANCEMENT_DESTROY_FAILED = "ENHANCEMENT_DESTROY_FAILED"
  const val ENHANCEMENT_BUFFER_NOT_FOUND = "ENHANCEMENT_BUFFER_NOT_FOUND"
  const val ENHANCEMENT_OUTPUT_NOT_EMPTY = "ENHANCEMENT_OUTPUT_NOT_EMPTY"
  const val ENHANCEMENT_OUT_OF_MEMORY = "ENHANCEMENT_OUT_OF_MEMORY"

  const val PIPELINE_FAILED = "PIPELINE_FAILED"
}